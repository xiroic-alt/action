<template>
  <MdScaffold :padded="false">
    <template #rail>
      <MdNavRail :items="navItems" :activeKey="tab" :showBack="false" @change="onTab" />
    </template>

    <MdTopAppBar :title="headerTitle" :subtitle="subtitleText">
      <MdChip :label="presetShortLabel" tone="default" @click="cyclePreset" />
      <MdChip :label="modelChipLabel" tone="primary" @click="cycleModel" />
      <MdChip label="笔尖扫" tone="default" @click="onScanButton" />
    </MdTopAppBar>

    <!-- 聊天视图 -->
    <div v-if="tab === 'chat'" class="chatPage">
      <scroller class="chatScroll" scrollDirection="vertical">
        <div v-for="m in messages" :key="m.id" :class="m.role === 'user' ? 'msgRowUser' : 'msgRowAi'">
          <div :class="m.role === 'user' ? 'bubbleUser' : 'bubbleAi'">
            <text class="roleTag">{{ m.role === "user" ? "我" : ("AI · " + (m.model || "模型")) }}</text>
            <div v-if="m.reasoning" class="thinkBoxInMsg" @click="toggleReason(m.id)">
              <text class="thinkTitle">{{ isExpanded(m.id) ? "▾ 思考过程（点击收起）" : "▸ 思考过程（点击展开）" }}</text>
              <text v-if="isExpanded(m.id) || !m.text" class="thinkContent">{{ m.reasoning }}</text>
            </div>
            <text class="msgText">{{ m.text || (busy && m.role === "assistant" ? "正在思考…" : "") }}</text>
            <div v-if="m.role === 'assistant' && m.text && !busy" class="msgActions">
              <text class="actionLink" @click="copyText(m.text)">复制</text>
              <text class="actionLink" @click="regenerateFrom(m.id)">重新生成</text>
            </div>
          </div>
        </div>
      </scroller>

      <div class="inputRow">
        <div class="inputGrow">
          <MdPromptBar
            :value="draft"
            :placeholder="activeProvider ? '输入问题，或用笔尖扫描…' : '请先到设置添加 Provider'"
            :streaming="busy"
            :showScan="true"
            :showMic="true"
            :disabled="false"
            @mic="onVoiceButton"
            @input="onInput"
            @submit="onSubmit"
            @stop="stopStreaming"
            @scan="onScanButton"
          />
        </div>
      </div>
    </div>

    <!-- 模型管理页（对齐原应用：唯一管理模型列表的页面） -->
    <scroller v-else-if="tab === 'models'" scrollDirection="vertical" class="pageScroller">
      <text class="secTitle">选择渠道（Provider）</text>
      <div class="chipWrap topChips">
        <MdChip v-for="p in providers" :key="p.id" :label="p.name" :selected="p.id === modelProviderId" @click="selectModelProvider(p.id)" />
      </div>

      <div class="formBox">
        <div class="rowBetween">
          <text class="itemTitle">{{ modelProvider ? modelProvider.name : '' }} 的模型</text>
          <text class="itemMeta">已添加 {{ (modelProvider && modelProvider.models.length) || 0 }} 个</text>
        </div>
        <div class="btnRow">
          <MdButton label="从网关获取候选" variant="tonal" :disabled="fetchingModels" @click="fetchCandidates" />
        </div>
        <text v-if="modelTip" class="itemSub">{{ modelTip }}</text>
      </div>

      <!-- 拉取到的候选模型：默认不添加，勾选后才加入 -->
      <div v-if="candidates.length" class="formBox">
        <div class="rowBetween">
          <text class="itemTitle">网关候选（{{ candidates.length }}）· 勾选后点添加</text>
          <MdChip :label="selectedCandidates.length ? '添加已选(' + selectedCandidates.length + ')' : '未选'" :selected="selectedCandidates.length > 0" @click="addSelectedCandidates" />
        </div>
        <MdTextField :value="candSearch" placeholder="搜索候选模型" label="搜索" @input="onCandSearchInput" />
        <div class="btnRow">
          <MdButton label="全选筛选" variant="outlined" @click="selectAllFilteredCand(true)" />
          <MdButton label="取消全选" variant="outlined" @click="selectAllFilteredCand(false)" />
          <MdButton label="关闭候选列表" variant="text" @click="clearCandidates" />
        </div>
        <div v-for="m in filteredCandidates" :key="m" class="candRow" @click="toggleCandidate(m)">
          <text class="candCheck">{{ selectedMap[m] ? "☑" : "☐" }}</text>
          <text class="candText">{{ m }}</text>
          <text class="itemMeta">{{ isAlreadyAdded(m) ? "已添加" : "" }}</text>
        </div>
      </div>

      <div class="formBox">
        <text class="itemTitle">手动添加模型</text>
        <MdTextField :value="newModelInput" placeholder="输入模型 ID，多个用逗号分隔" label="模型 ID" @input="onNewModelInput" />
        <div class="btnRow">
          <MdButton label="添加模型" variant="filled" icon="md:add" @click="addModelManually" />
        </div>
      </div>

      <text class="secTitle">已添加的模型（点标签切换当前，按钮开关启用）</text>
      <MdTextField :value="modelSearch" placeholder="筛选已添加模型…" label="筛选" @input="onModelSearchInput" />
      <div v-for="m in filteredModels" :key="m" class="providerBox">
        <div class="rowBetween">
          <text :class="isModelEnabled(m) ? 'itemTitle' : 'itemSub'">{{ m }}</text>
          <text class="itemMeta">{{ (modelProvider && modelProvider.activeModel === m) ? '★ 当前' : '' }}</text>
        </div>
        <div class="btnRow">
          <MdButton label="设为当前" variant="tonal" @click="useModelOnPage(m)" />
          <MdButton :label="isModelEnabled(m) ? '启用中' : '已停用'" :variant="isModelEnabled(m) ? 'filled' : 'outlined'" @click="toggleModelEnabled(m)" />
          <MdButton label="移除" variant="outlined" @click="removeModelOnPage(m)" />
        </div>
      </div>
      <text v-if="!filteredModels.length" class="secTitle">尚未添加模型，可点上方“从网关获取候选”勾选添加</text>
    </scroller>

    <!-- 设置视图（对齐原应用：管理渠道与密钥，密钥默认星号隐藏） -->
    <scroller v-else-if="tab === 'settings'" scrollDirection="vertical" class="pageScroller">
      <text class="secTitle">渠道列表（点卡片切换当前渠道）</text>
      <div v-for="p in providers" :key="p.id" class="providerBox" @click="selectProvider(p.id)">
        <div class="rowBetween">
          <text class="itemTitle">{{ p.name }} {{ p.id === activeProviderId ? '✓' : '' }}</text>
          <text class="itemMeta">{{ p.api === 'responses' ? 'Responses' : 'Chat' }}</text>
        </div>
        <text class="itemSub">Base URL：{{ p.baseUrl }}</text>
        <text class="itemSub">API 密钥：{{ maskKey(p.apiKey) }}</text>
        <text class="itemSub">当前模型：{{ p.activeModel }}（到“模型”页修改）</text>
      </div>

      <text class="secTitle">{{ editingId ? '编辑渠道' : '新增渠道' }}</text>
      <div class="formBox">
        <MdTextField :value="form.name" placeholder="名称（如 DeepSeek）" label="名称" @input="onNameInput" />
        <MdTextField :value="form.baseUrl" placeholder="https://api.example.com/v1" label="Base URL" @input="onUrlInput" />
        <div class="formBox">
          <div class="rowBetween">
            <text class="itemSub">API 密钥：{{ keyVisible ? form.apiKey : maskKey(form.apiKey) }}</text>
            <MdChip :label="keyVisible ? '隐藏' : '显示'" @click="toggleKeyVisible" />
          </div>
          <div class="btnRow">
            <MdButton label="修改密钥" variant="tonal" @click="promptEditKey" />
            <MdButton v-if="form.apiKey" label="清除" variant="text" @click="form.apiKey = ''" />
          </div>
        </div>
        <div class="btnRow">
          <MdChip label="Chat" :selected="form.api === 'chat'" @click="form.api = 'chat'" />
          <MdChip label="Responses" :selected="form.api === 'responses'" @click="form.api = 'responses'" />
          <MdChip label="+ 新建渠道" @click="resetForm" />
        </div>
        <div class="btnRow">
          <MdButton label="保存渠道" variant="filled" icon="md:check" @click="saveForm" />
          <MdButton v-if="editingId" label="删除渠道" variant="outlined" @click="deleteCurrentProvider" />
        </div>
        <text v-if="settingsTip" class="itemSub">{{ settingsTip }}</text>
      </div>

      <text class="secTitle">预设（系统提示词）</text>
      <div class="formBox">
        <div class="chipWrap">
          <MdChip v-for="pr in presets" :key="pr.id" :label="pr.name" :selected="pr.id === activePresetId" @click="selectPreset(pr.id)" />
        </div>
        <MdTextField :value="presetFormName" placeholder="预设名称" label="预设名称" @input="onPresetNameInput" />
        <MdTextField :value="presetFormPrompt" placeholder="系统提示词内容" label="提示词" :multiline="true" @input="onPresetPromptInput" />
        <div class="btnRow">
          <MdButton label="新建预设" variant="tonal" @click="newPresetForm" />
          <MdButton label="保存预设" variant="filled" @click="savePresetForm" />
          <MdButton v-if="activePresetId !== 'default'" label="删除预设" variant="outlined" @click="deletePresetForm" />
        </div>
      </div>

      <text class="secTitle">推理强度与联网</text>
      <div class="formBox">
        <div class="btnRow">
          <MdChip label="默认" :selected="effort === ''" @click="setEffort('')" />
          <MdChip label="低" :selected="effort === 'low'" @click="setEffort('low')" />
          <MdChip label="中" :selected="effort === 'medium'" @click="setEffort('medium')" />
          <MdChip label="高" :selected="effort === 'high'" @click="setEffort('high')" />
        </div>
        <div class="btnRow">
          <MdChip :label="webSearch ? '联网搜索：开' : '联网搜索：关'" :selected="webSearch" @click="toggleWebSearch" />
        </div>
      </div>
    </scroller>

    <!-- 历史会话视图 -->
    <scroller v-else scrollDirection="vertical" class="pageScroller">
      <div class="formBox">
        <MdButton label="新聊天" icon="md:add" variant="filled" @click="newChat" />
      </div>
      <div v-for="s in sessions" :key="s.id" class="providerBox" @click="openSession(s.id)">
        <div class="rowBetween">
          <text class="itemTitle">{{ s.title }}</text>
          <text class="itemMeta">{{ s.messages.length }} 条</text>
        </div>
        <div class="btnRow">
          <MdButton label="删除" variant="outlined" @click="removeSession(s.id)" />
        </div>
      </div>
      <text v-if="!sessions.length" class="secTitle">暂无历史会话</text>
    </scroller>
  </MdScaffold>
</template>

<script lang="ts">
import { definePage, setClipboardText, onScanResult, toast, writeTextSync, openIme } from "@openfalcon/sdk";
import {
  MdButton, MdChip, MdNavRail, MdPromptBar, MdScaffold, MdTopAppBar, MdTextField,
} from "@openfalcon/ui";
import type { Provider, ChatSession, Msg, Preset } from "../lib/store";
import {
  loadProviders, saveProviders, loadActiveProviderId, saveActiveProviderId,
  loadSessions, saveSession, deleteSession, loadSettings, saveSettings,
  loadPresets, savePresets, loadActivePresetId, saveActivePresetId,
  loadModelSync, saveModelSync, syncProvidersFromExternal,
} from "../lib/store";
import { streamChat, listModels } from "../lib/api";

function uid(prefix: string): string {
  return prefix + "_" + Date.now() + "_" + Math.floor(Math.random() * 10000);
}

export default definePage({
  name: "PenChatIndex",
  components: {
    MdScaffold, MdNavRail, MdTopAppBar, MdChip, MdButton, MdPromptBar, MdTextField,
  },
  data() {
    const settings = loadSettings();
    const presets = loadPresets();
    const activePresetId = loadActivePresetId();
    const curPreset = presets.find((p) => p.id === activePresetId) || presets[0];
    return {
      tab: "chat",
      navItems: [
        { key: "chat", icon: "md:chat", label: "聊天" },
        { key: "models", icon: "md:memory", label: "模型" },
        { key: "history", icon: "md:history", label: "历史" },
        { key: "settings", icon: "md:tune", label: "设置" },
      ],
      providers: syncProvidersFromExternal(loadProviders()) as Provider[],
      activeProviderId: loadActiveProviderId(),
      sessions: loadSessions() as ChatSession[],
      sessionId: "",
      messages: [] as Msg[],
      expandedReason: {} as Record<string, boolean>,
      draft: "",
      busy: false,
      effort: settings.effort || "",
      webSearch: Boolean(settings.webSearch),
      abortController: null as any,
      offScan: null as null | (() => void),
      presets: presets as Preset[],
      activePresetId: curPreset ? curPreset.id : "default",
      presetFormName: curPreset ? curPreset.name : "",
      presetFormPrompt: curPreset ? curPreset.prompt : "",
      editingId: "",
      keyVisible: false,
      fetchingModels: false,
      settingsTip: "",
      form: { name: "", baseUrl: "", apiKey: "", api: "chat" } as {
        name: string; baseUrl: string; apiKey: string; api: "chat" | "responses";
      },
      modelProviderId: loadActiveProviderId() || (loadProviders()[0]?.id || ""),
      modelSearch: "",
      newModelInput: "",
      modelTip: "",
      modelSyncMap: loadModelSync(),
      candidates: [] as string[],
      candSearch: "",
      selectedMap: {} as Record<string, boolean>,
    };
  },
  computed: {
    activeProvider(): Provider | null {
      return (this as any).providers.find((p: Provider) => p.id === (this as any).activeProviderId) || null;
    },
    activePreset(): Preset | null {
      return (this as any).presets.find((p: Preset) => p.id === (this as any).activePresetId) || null;
    },
    presetShortLabel(): string {
      return (this as any).activePreset?.name || "默认预设";
    },
    headerTitle(): string {
      if ((this as any).tab === "settings") return "设置";
      if ((this as any).tab === "models") return "模型管理";
      if ((this as any).tab === "history") return "历史会话";
      const s = (this as any).sessions.find((x: ChatSession) => x.id === (this as any).sessionId);
      return s ? s.title.slice(0, 12) : "PenChat";
    },
    subtitleText(): string {
      return (this as any).activeProvider ? (this as any).activeProvider.name : "未配置模型";
    },
    modelChipLabel(): string {
      return (this as any).activeProvider?.activeModel?.split("/").pop()?.slice(0, 12) || "无模型";
    },
    modelProvider(): Provider | null {
      const self = this as any;
      return self.providers.find((p: Provider) => p.id === self.modelProviderId) || null;
    },
    filteredModels(): string[] {
      const self = this as any;
      const p: Provider | null = self.modelProvider;
      if (!p) return [];
      const q = String(self.modelSearch || "").toLowerCase().trim();
      if (!q) return p.models.slice();
      return p.models.filter((m: string) => m.toLowerCase().indexOf(q) >= 0);
    },
    filteredCandidates(): string[] {
      const self = this as any;
      const q = String(self.candSearch || "").toLowerCase().trim();
      if (!q) return self.candidates.slice();
      return self.candidates.filter((m: string) => m.toLowerCase().indexOf(q) >= 0);
    },
    selectedCandidates(): string[] {
      const self = this as any;
      const map = self.selectedMap || {};
      return self.candidates.filter((m: string) => map[m]);
    },
  },
  mounted() {
    const self = this as any;
    if (!self.activeProviderId && self.providers.length) self.activeProviderId = self.providers[0].id;
    self.startScanListener();
  },
  beforeDestroy() {
    (this as any).stopStreaming();
    (this as any).stopScanListener();
  },
  methods: {
    maskKey(key: string): string {
      if (!key) return "未设置";
      if (key.length <= 8) return "••••••••";
      return "••••••••" + key.slice(-4);
    },
    toggleKeyVisible() { (this as any).keyVisible = !(this as any).keyVisible; },
    async promptEditKey() {
      const self = this as any;
      try {
        const res = await openIme({
          text: "",
          placeholder: "粘贴或输入新的 API 密钥（留空保持不变）",
          inputType: "password",
          keyboardMode: "default",
          maxLength: 256,
        } as any);
        if (res && res.confirmed && typeof res.text === "string" && res.text.trim()) {
          self.form.apiKey = res.text.trim();
          toast("密钥已更新，点“保存渠道”生效");
        }
      } catch (e: any) {
        toast("打开输入法失败：" + (e?.message || String(e)));
      }
    },
    onTab(key: string) {
      const self = this as any;
      self.tab = key;
      if (key === "history") self.sessions = loadSessions();
      if (key === "models") {
        if (!self.modelProviderId) self.modelProviderId = self.activeProviderId || (self.providers[0] && self.providers[0].id) || "";
        self.candidates = [];
        self.selectedMap = {};
      }
      if (key === "settings") {
        self.loadFormForProvider(self.activeProvider);
        self.syncPresetForm();
      }
    },
    onNameInput(v: any) { (this as any).form.name = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    onUrlInput(v: any) { (this as any).form.baseUrl = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    onCandSearchInput(v: any) { (this as any).candSearch = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    onModelSearchInput(v: any) { (this as any).modelSearch = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    onNewModelInput(v: any) { (this as any).newModelInput = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    onPresetNameInput(v: any) { (this as any).presetFormName = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    onPresetPromptInput(v: any) { (this as any).presetFormPrompt = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    onInput(v: any) { (this as any).draft = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    isExpanded(id: string): boolean {
      const exp = (this as any).expandedReason;
      return exp[id] !== undefined ? Boolean(exp[id]) : true;
    },
    toggleReason(id: string) {
      const self = this as any;
      const map = Object.assign({}, self.expandedReason);
      map[id] = !self.isExpanded(id);
      self.expandedReason = map;
    },
    copyText(text: string) {
      try { setClipboardText(text); } catch { /* ignore */ }
      toast("已复制到剪贴板");
    },
    loadFormForProvider(p: Provider | null) {
      const self = this as any;
      self.keyVisible = false;
      if (p) {
        self.editingId = p.id;
        self.form = { name: p.name, baseUrl: p.baseUrl, apiKey: p.apiKey, api: p.api };
      } else {
        self.editingId = "";
        self.form = { name: "", baseUrl: "", apiKey: "", api: "chat" };
      }
      self.settingsTip = "";
    },
    resetForm() { (this as any).loadFormForProvider(null); },
    selectProvider(id: string) {
      const self = this as any;
      self.activeProviderId = id;
      saveActiveProviderId(id);
      self.loadFormForProvider(self.activeProvider);
    },
    saveForm() {
      const self = this as any;
      const f = self.form;
      if (!f.baseUrl.trim() || !f.apiKey.trim()) {
        self.settingsTip = "请填写 Base URL 与 API Key";
        return;
      }
      const id = self.editingId || uid("prov");
      const old = self.providers.find((p: Provider) => p.id === id);
      const next: Provider = {
        id,
        name: f.name.trim() || f.baseUrl.slice(0, 16),
        baseUrl: f.baseUrl.trim(),
        apiKey: f.apiKey.trim(),
        api: f.api,
        models: old ? old.models.slice() : [],
        activeModel: old ? old.activeModel : "",
        enabledModels: old && old.enabledModels ? old.enabledModels.slice() : undefined,
      };
      const list = self.providers.filter((p: Provider) => p.id !== id);
      list.unshift(next);
      self.providers = list;
      self.activeProviderId = id;
      self.editingId = id;
      saveProviders(list);
      saveActiveProviderId(id);
      self.settingsTip = "渠道已保存（模型请到“模型”页管理）";
      toast("渠道已保存");
    },
    deleteCurrentProvider() {
      const self = this as any;
      if (!self.editingId) return;
      const list = self.providers.filter((p: Provider) => p.id !== self.editingId);
      self.providers = list;
      if (self.activeProviderId === self.editingId) self.activeProviderId = list[0]?.id || "";
      saveProviders(list);
      saveActiveProviderId(self.activeProviderId);
      self.loadFormForProvider(self.activeProvider);
      self.settingsTip = "已删除";
    },
    // ---------- 模型页方法 ----------
    selectModelProvider(pid: string) {
      const self = this as any;
      self.modelProviderId = pid;
      self.candidates = [];
      self.selectedMap = {};
      self.modelTip = "";
    },
    clearCandidates() {
      const self = this as any;
      self.candidates = [];
      self.selectedMap = {};
    },
    isAlreadyAdded(m: string): boolean {
      const p = (this as any).modelProvider as Provider | null;
      return Boolean(p && p.models.indexOf(m) >= 0);
    },
    toggleCandidate(m: string) {
      const self = this as any;
      const map = Object.assign({}, self.selectedMap);
      map[m] = !map[m];
      self.selectedMap = map;
    },
    selectAllFilteredCand(on: boolean) {
      const self = this as any;
      const map = Object.assign({}, self.selectedMap);
      for (const m of self.filteredCandidates as string[]) {
        if (!self.isAlreadyAdded(m)) map[m] = on;
      }
      self.selectedMap = map;
    },
    addSelectedCandidates() {
      const self = this as any;
      const p: Provider | null = self.modelProvider;
      if (!p) return;
      const picked = self.selectedCandidates as string[];
      if (!picked.length) {
        self.modelTip = "请先勾选要添加的模型（不会自动添加全部）";
        return;
      }
      for (const m of picked) {
        if (p.models.indexOf(m) < 0) p.models.push(m);
        if (!p.enabledModels) p.enabledModels = p.models.slice();
        if (p.enabledModels.indexOf(m) < 0) p.enabledModels.push(m);
      }
      if (!p.activeModel && p.models.length) p.activeModel = picked[0];
      self.persistModelList(p);
      self.modelTip = "已添加你勾选的 " + picked.length + " 个模型";
      // 只把已添加的从候选列表移除，剩下的还能继续挑
      self.candidates = self.candidates.filter((m: string) => picked.indexOf(m) < 0);
      self.selectedMap = {};
      toast("已添加 " + picked.length + " 个模型");
    },
    async fetchCandidates() {
      const self = this as any;
      const p: Provider | null = self.modelProvider;
      if (!p) return;
      self.fetchingModels = true;
      self.modelTip = "正在获取候选模型…";
      try {
        const models = await listModels(p);
        self.candidates = models;
        self.selectedMap = {};
        self.candSearch = "";
        self.modelTip = models.length
          ? "获取到 " + models.length + " 个候选模型，请勾选后点“添加已选”（不会自动全部添加）"
          : "网关返回 0 个模型";
      } catch (e: any) {
        self.modelTip = "拉取失败：" + (e?.message || String(e));
      } finally {
        self.fetchingModels = false;
      }
    },
    isModelEnabled(m: string): boolean {
      const self = this as any;
      const p: Provider | null = self.modelProvider;
      if (!p) return false;
      const en: string[] = p.enabledModels || p.models;
      return en.indexOf(m) >= 0;
    },
    persistModelList(p: Provider) {
      const self = this as any;
      if (!p.models.length) {
        p.activeModel = "";
        p.enabledModels = [];
      } else {
        if (!p.enabledModels) p.enabledModels = p.models.slice();
        if (!p.enabledModels.length) p.enabledModels = p.models.slice(0, 1);
        if (p.enabledModels.indexOf(p.activeModel) < 0) p.activeModel = p.enabledModels[0];
      }
      const list = self.providers.map((x: Provider) => (x.id === p.id ? p : x));
      self.providers = list;
      saveProviders(list);
      const sync = Object.assign({}, self.modelSyncMap || {});
      sync[p.id] = { models: p.models.slice(), enabledModels: (p.enabledModels || p.models).slice(), defaultModel: p.activeModel };
      self.modelSyncMap = sync;
      saveModelSync(sync);
    },
    toggleModelEnabled(m: string) {
      const self = this as any;
      const p: Provider | null = self.modelProvider;
      if (!p) return;
      const en = (p.enabledModels || p.models.slice()).slice();
      const idx = en.indexOf(m);
      if (idx >= 0) { if (en.length > 1) en.splice(idx, 1); }
      else en.push(m);
      p.enabledModels = en;
      self.persistModelList(p);
    },
    useModelOnPage(m: string) {
      const self = this as any;
      const p: Provider | null = self.modelProvider;
      if (!p) return;
      if (!p.enabledModels) p.enabledModels = [];
      if (p.enabledModels.indexOf(m) < 0) p.enabledModels.push(m);
      p.activeModel = m;
      self.persistModelList(p);
      self.activeProviderId = p.id;
      saveActiveProviderId(p.id);
      toast("已设为当前模型：" + m);
    },
    addModelManually() {
      const self = this as any;
      const p: Provider | null = self.modelProvider;
      const val = String(self.newModelInput || "").trim();
      if (!p || !val) return;
      const parts = val.split(",").map((s: string) => s.trim()).filter(Boolean);
      let added = 0;
      for (const m of parts) {
        if (p.models.indexOf(m) < 0) { p.models.push(m); added++; }
        if (!p.enabledModels) p.enabledModels = [];
        if (p.enabledModels.indexOf(m) < 0) p.enabledModels.push(m);
      }
      if (!p.activeModel && parts.length) p.activeModel = parts[0];
      self.newModelInput = "";
      self.persistModelList(p);
      self.modelTip = "已添加 " + added + " 个模型";
    },
    removeModelOnPage(m: string) {
      const self = this as any;
      const p: Provider | null = self.modelProvider;
      if (!p) return;
      p.models = p.models.filter((x: string) => x !== m);
      p.enabledModels = (p.enabledModels || []).filter((x: string) => x !== m);
      self.persistModelList(p);
    },
    setModelForProvider(pid: string, model: string) {
      const self = this as any;
      const p = self.providers.find((x: Provider) => x.id === pid);
      if (!p) return;
      p.activeModel = model;
      self.activeProviderId = pid;
      self.providers = self.providers.slice();
      saveProviders(self.providers);
      saveActiveProviderId(pid);
      toast("已切换到 " + model);
    },
    setEffort(v: string) {
      const self = this as any;
      self.effort = v;
      saveSettings({ autoSendImage: true, effort: v, webSearch: self.webSearch });
    },
    toggleWebSearch() {
      const self = this as any;
      self.webSearch = !self.webSearch;
      saveSettings({ autoSendImage: true, effort: self.effort, webSearch: self.webSearch });
      toast(self.webSearch ? "已开启联网搜索参数" : "已关闭联网搜索");
    },
    cycleModel() {
      const self = this as any;
      const p: Provider | null = self.activeProvider;
      if (!p) return;
      const pool = (p.enabledModels && p.enabledModels.length) ? p.enabledModels : p.models;
      if (pool.length < 2) return;
      const idx = pool.indexOf(p.activeModel);
      p.activeModel = pool[(idx + 1) % pool.length];
      saveProviders(self.providers);
      toast("已切换模型：" + p.activeModel);
    },
    syncPresetForm() {
      const self = this as any;
      const p = self.presets.find((x: Preset) => x.id === self.activePresetId) || self.presets[0];
      self.presetFormName = p ? p.name : "";
      self.presetFormPrompt = p ? p.prompt : "";
    },
    selectPreset(id: string) {
      const self = this as any;
      self.activePresetId = id;
      saveActivePresetId(id);
      self.syncPresetForm();
      toast("当前预设：" + (self.activePreset ? self.activePreset.name : id));
    },
    cyclePreset() {
      const self = this as any;
      if (!self.presets.length) return;
      const idx = self.presets.findIndex((p: Preset) => p.id === self.activePresetId);
      self.selectPreset(self.presets[(idx + 1) % self.presets.length].id);
    },
    newPresetForm() {
      const self = this as any;
      self.activePresetId = uid("preset");
      self.presetFormName = "新预设";
      self.presetFormPrompt = "";
    },
    savePresetForm() {
      const self = this as any;
      const id = self.activePresetId || uid("preset");
      const item: Preset = { id, name: self.presetFormName.trim() || "未命名预设", prompt: self.presetFormPrompt };
      const list = self.presets.filter((p: Preset) => p.id !== id);
      list.push(item);
      self.presets = list;
      self.activePresetId = id;
      savePresets(list);
      saveActivePresetId(id);
      toast("预设已保存：" + item.name);
    },
    deletePresetForm() {
      const self = this as any;
      const list = self.presets.filter((p: Preset) => p.id !== self.activePresetId);
      self.presets = list.length ? list : [{ id: "default", name: "默认预设", prompt: "" }];
      self.activePresetId = "default";
      savePresets(self.presets);
      saveActivePresetId("default");
      self.syncPresetForm();
      toast("已删除预设");
    },
    newChat() {
      const self = this as any;
      self.stopStreaming();
      self.sessionId = "";
      self.messages = [];
      self.draft = "";
      self.tab = "chat";
    },
    openSession(id: string) {
      const self = this as any;
      const s = self.sessions.find((x: ChatSession) => x.id === id);
      if (s) {
        self.stopStreaming();
        self.sessionId = s.id;
        self.messages = s.messages.slice();
        if (s.presetId) { self.activePresetId = s.presetId; saveActivePresetId(s.presetId); }
        self.tab = "chat";
      }
    },
    removeSession(id: string) {
      deleteSession(id);
      (this as any).sessions = loadSessions();
      if ((this as any).sessionId === id) (this as any).messages = [];
    },
    clearSession() {
      const self = this as any;
      self.stopStreaming();
      if (self.sessionId) deleteSession(self.sessionId);
      self.sessionId = "";
      self.messages = [];
      self.sessions = loadSessions();
      toast("已清空当前会话");
    },
    startScanListener() {
      const self = this as any;
      self.offScan = onScanResult((ev) => {
        if (!ev || !ev.text) return;
        self.draft = (self.draft ? self.draft + "\n" : "") + ev.text;
        toast("扫描文字已填入输入框");
      });
    },
    stopScanListener() {
      const self = this as any;
      if (self.offScan) self.offScan();
      self.offScan = null;
    },
    async onScanButton() {
      const self = this as any;
      toast("正在打开输入法，请在键盘内用笔尖划扫");
      try {
        const res = await openIme({
          text: self.draft || "", placeholder: "用笔尖扫描或输入", inputType: "text", keyboardMode: "pinyin26", maxLength: 2000,
        } as any);
        if (res && res.text !== undefined) self.draft = res.text;
      } catch (e: any) {
        toast("打开输入法失败：" + (e?.message || String(e)));
      }
    },
    async onVoiceButton() {
      const self = this as any;
      try {
        const mod = (globalThis as any).require ? (globalThis as any).require("asr") : null;
        if (mod && mod.start) {
          await mod.start({});
          toast("已开始语音识别，请说话…");
        }
      } catch { /* ignore */ }
      await self.onScanButton();
    },
    onSubmit(v: any) {
      const val = typeof v === "string" ? v : (this as any).draft;
      const text = String(val || (this as any).draft || "").trim();
      if (!text) return;
      (this as any).draft = "";
      (this as any).sendQuestion(text);
    },
    stopStreaming() {
      const self = this as any;
      if (self.abortController) {
        try { self.abortController.abort(); } catch { /* ignore */ }
      }
      self.busy = false;
    },
    regenerateFrom(msgId: string) {
      const self = this as any;
      if (self.busy) return;
      const idx = self.messages.findIndex((m: Msg) => m.id === msgId);
      if (idx < 0) return;
      let uIdx = -1;
      for (let i = idx - 1; i >= 0; i--) {
        if (self.messages[i].role === "user") { uIdx = i; break; }
      }
      if (uIdx < 0) return;
      const question = self.messages[uIdx].text;
      self.messages = self.messages.slice(0, uIdx);
      self.sendQuestion(question);
    },
    sendQuestion(text: string) {
      const self = this as any;
      const p: Provider | null = self.activeProvider;
      if (!p || !p.activeModel) {
        toast("当前渠道还没有选定模型，请到“模型”页添加并设为当前");
        self.tab = "models";
        return;
      }
      self.stopStreaming();
      const userMsg: Msg = { id: uid("u"), role: "user", text, status: "ok", at: Date.now() };
      self.messages.push(userMsg);
      let sid = self.sessionId;
      if (!sid) sid = uid("sess");
      self.sessionId = sid;
      const history = self.messages
        .filter((m: Msg) => m.status === "ok" && m.text)
        .map((m: Msg) => ({ role: m.role, text: m.text }));
      const preset = self.activePreset;
      const aiMsg: Msg = {
        id: uid("a"), role: "assistant", text: "", reasoning: "", model: p.activeModel, status: "ok", at: Date.now(),
      };
      self.messages.push(aiMsg);
      const map = Object.assign({}, self.expandedReason);
      map[aiMsg.id] = true;
      self.expandedReason = map;
      self.busy = true;
      const AC = (globalThis as any).AbortController;
      const ctrl = AC ? new AC() : { signal: undefined, abort: () => {} };
      self.abortController = ctrl;

      streamChat(p, history, {
        effort: self.effort,
        systemPrompt: preset ? preset.prompt : "",
        webSearch: self.webSearch,
        signal: ctrl.signal,
      }, {
        onText: (delta) => {
          self.messages = self.messages.map((m: Msg) => (m.id === aiMsg.id ? { ...m, text: m.text + delta } : m));
        },
        onReasoning: (delta) => {
          self.messages = self.messages.map((m: Msg) => (m.id === aiMsg.id ? { ...m, reasoning: (m.reasoning || "") + delta } : m));
        },
        onDone: () => { self.busy = false; self.persistSession(sid, text); },
        onError: (err) => {
          self.busy = false;
          self.messages = self.messages.map((m: Msg) =>
            m.id === aiMsg.id ? { ...m, text: (m.text ? m.text + "\n\n" : "") + "❌ " + err.message, status: "error" } : m
          );
          self.persistSession(sid, text);
        },
      });
    },
    persistSession(sid: string, firstQuestion: string) {
      const self = this as any;
      const old = self.sessions.find((s: ChatSession) => s.id === sid);
      const s: ChatSession = {
        id: sid,
        title: old?.title || firstQuestion.slice(0, 24),
        updatedAt: Date.now(),
        presetId: self.activePresetId,
        model: self.activeProvider?.activeModel || "",
        messages: self.messages,
      };
      saveSession(s);
      self.sessions = loadSessions();
    },
  },
});
</script>

<style>
.chatPage { display: flex; flex-direction: column; flex: 1; height: 222px; min-height: 0; }
.chatScroll { flex: 1; height: 166px; min-height: 0; padding: 6px 12px; }
.msgRowUser { display: flex; flex-direction: row; justify-content: flex-end; margin-bottom: 6px; }
.msgRowAi { display: flex; flex-direction: row; justify-content: flex-start; margin-bottom: 6px; }
.bubbleUser { max-width: 78%; padding: 6px 10px; border-radius: 12px; background-color: #2563EB; }
.bubbleAi { max-width: 88%; padding: 6px 10px; border-radius: 12px; background-color: #27272A; }
.roleTag { font-size: 10px; color: #93C5FD; margin-bottom: 2px; }
.thinkBoxInMsg { background-color: #1E1B2E; border-radius: 8px; padding: 4px 8px; margin: 2px 0 6px 0; }
.thinkTitle { font-size: 11px; color: #A78BFA; }
.thinkContent { font-size: 11px; color: #C4B5FD; line-height: 16px; margin-top: 2px; }
.msgText { font-size: 13px; color: #F4F4F5; line-height: 19px; }
.msgActions { display: flex; flex-direction: row; gap: 14px; margin-top: 4px; }
.actionLink { font-size: 11px; color: #93C5FD; }
.pageScroller { flex: 1; height: 220px; min-height: 0; width: 100%; }
.rowBetween { display: flex; flex-direction: row; align-items: center; justify-content: space-between; }
.secTitle { font-size: 13px; font-weight: 700; color: #E4E4E7; padding: 10px 12px 4px 12px; }
.providerBox { background-color: #18181B; border-radius: 8px; padding: 8px; margin: 4px 8px; width: 860px; }
.itemTitle { font-size: 14px; font-weight: 700; color: #FFFFFF; }
.itemMeta { font-size: 11px; color: #93C5FD; }
.itemSub { font-size: 11px; color: #A1A1AA; margin-top: 3px; }
.chipWrap { display: flex; flex-direction: row; flex-wrap: wrap; gap: 6px; margin-top: 6px; }
.topChips { padding: 0 10px 4px 10px; }
.formBox { display: flex; flex-direction: column; width: 860px; background-color: #18181B; border-radius: 10px; padding: 10px; margin: 4px 10px; }
.btnRow { display: flex; flex-direction: row; align-items: center; gap: 8px; flex-wrap: wrap; margin-top: 4px; }
.candRow { display: flex; flex-direction: row; align-items: center; gap: 10px; padding: 7px 6px; border-bottom-width: 1px; border-bottom-color: #27272A; }
.candCheck { font-size: 15px; color: #93C5FD; width: 24px; }
.candText { font-size: 13px; color: #F4F4F5; flex: 1; }
</style>
