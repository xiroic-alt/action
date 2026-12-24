<template>
  <MdScaffold :padded="false">
    <template #rail>
      <MdNavRail :items="navItems" :activeKey="tab" :showBack="false" @change="onTab" />
    </template>

    <MdTopAppBar :title="headerTitle" :subtitle="subtitleText">
      <MdChip :label="modelChipLabel" tone="primary" @click="cycleModel" />
      <MdChip :label="scanning ? '扫描中' : '笔尖扫'" :tone="scanning ? 'amber' : 'default'" @click="toggleScanListen" />
    </MdTopAppBar>

    <!-- 聊天视图 -->
    <div v-if="tab === 'chat'" class="chatPage">
      <scroller class="chatScroll" scrollDirection="vertical">
        <div v-for="m in messages" :key="m.id" :class="m.role === 'user' ? 'msgRowUser' : 'msgRowAi'">
          <div :class="m.role === 'user' ? 'bubbleUser' : 'bubbleAi'">
            <text class="roleTag">{{ m.role === "user" ? "我" : "AI" }}</text>
            <text v-if="m.imageUri" class="imageTag">[扫描图片]</text>
            <text class="msgText">{{ m.text || (busy && m.role === "assistant" ? "正在思考…" : "") }}</text>
          </div>
        </div>
        <div v-if="reasoningText" class="reasonBox">
          <text class="reasonLabel">思考过程</text>
          <text class="reasonText" :lines="3">{{ reasoningText }}</text>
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

    <!-- 设置视图 -->
    <scroller v-else-if="tab === 'settings'" scrollDirection="vertical" class="pageScroller">
      <text class="secTitle">已保存 Provider（点名称切换）</text>
      <div v-for="p in providers" :key="p.id" :style="p.id === activeProviderId ? 'background-color: #1E293B; border-radius: 8px; padding: 8px; margin: 4px 8px;' : 'background-color: #18181B; border-radius: 8px; padding: 8px; margin: 4px 8px;'" @click="selectProvider(p.id)">
        <div class="rowBetween">
          <text class="itemTitle">{{ p.name }} {{ p.id === activeProviderId ? '✓' : '' }}</text>
          <text class="itemMeta">{{ p.api === 'responses' ? 'Responses' : 'Chat' }}</text>
        </div>
        <text class="itemSub">{{ p.baseUrl }}</text>
        <text class="itemSub">模型（点标签切换）：当前 {{ p.id === activeProviderId ? p.activeModel : '-' }}</text>
        <div class="chipWrap">
          <MdChip v-for="m in p.models.slice(0, 8)" :key="m" :label="m.split('/').pop().slice(0, 14)" :selected="p.activeModel === m" @click="setModelForProvider(p.id, m)" />
        </div>
      </div>

      <text class="secTitle">{{ editingId ? '编辑 Provider' : '新增 Provider' }}</text>
      <div class="formBox">
        <MdTextField :value="form.name" placeholder="名称（如 DeepSeek）" label="名称" @input="onNameInput" />
        <MdTextField :value="form.baseUrl" placeholder="https://api.example.com/v1" label="Base URL" @input="onUrlInput" />
        <MdTextField :value="form.apiKey" placeholder="sk-..." label="API Key" inputType="password" @input="onKeyInput" />
        <div class="btnRow">
          <MdChip label="Chat" :selected="form.api === 'chat'" @click="form.api = 'chat'" />
          <MdChip label="Responses" :selected="form.api === 'responses'" @click="form.api = 'responses'" />
          <MdChip label="+ 新建" @click="resetForm" />
        </div>
        <MdTextField :value="form.modelsText" placeholder="模型 ID，逗号分隔" label="模型列表" @input="onModelsInput" />
        <div class="btnRow">
          <MdButton label="拉取模型" variant="tonal" :disabled="fetchingModels" @click="onFetchModels" />
          <MdButton label="保存" variant="filled" icon="md:check" @click="saveForm" />
          <MdButton v-if="editingId" label="删除" variant="outlined" @click="deleteCurrentProvider" />
        </div>
        <text v-if="settingsTip" class="itemSub">{{ settingsTip }}</text>
      </div>

      <text class="secTitle">推理强度</text>
      <div class="formBox">
        <div class="btnRow">
          <MdChip label="默认" :selected="effort === ''" @click="setEffort('')" />
          <MdChip label="低" :selected="effort === 'low'" @click="setEffort('low')" />
          <MdChip label="中" :selected="effort === 'medium'" @click="setEffort('medium')" />
          <MdChip label="高" :selected="effort === 'high'" @click="setEffort('high')" />
        </div>
      </div>

      <text class="secTitle">其他</text>
      <div class="formBox">
        <MdButton label="清空当前会话" variant="outlined" @click="clearSession" />
      </div>
    </scroller>

    <!-- 历史会话视图 -->
    <scroller v-else scrollDirection="vertical" class="pageScroller">
      <div class="formBox">
        <MdButton label="新聊天" icon="md:add" variant="filled" @click="newChat" />
      </div>
      <div v-for="s in sessions" :key="s.id" class="formBox" @click="openSession(s.id)">
        <text class="itemTitle">{{ s.title }}</text>
        <text class="itemSub">{{ s.messages.length }} 条消息</text>
      </div>
      <text v-if="!sessions.length" class="secTitle">暂无历史会话</text>
    </scroller>
  </MdScaffold>
</template>

<script lang="ts">
import { definePage, onScanResult, toast } from "@openfalcon/sdk";
import {
  MdButton, MdCard, MdChip, MdEmptyState, MdNavRail, MdPromptBar, MdScaffold, MdScroller, MdTopAppBar, MdTextField,
} from "@openfalcon/ui";
import type { Provider, ChatSession, Msg } from "../lib/store";
import {
  loadProviders, saveProviders, loadActiveProviderId, saveActiveProviderId,
  loadSessions, saveSession, deleteSession, loadSettings, saveSettings,
} from "../lib/store";
import { streamChat, listModels } from "../lib/api";

function uid(prefix: string): string {
  return prefix + "_" + Date.now() + "_" + Math.floor(Math.random() * 10000);
}

export default definePage({
  name: "PenChatIndex",
  components: {
    MdScaffold, MdNavRail, MdTopAppBar, MdScroller, MdCard, MdChip, MdButton,
    MdPromptBar, MdTextField, MdEmptyState,
  },
  data() {
    const settings = loadSettings();
    return {
      tab: "chat",
      navItems: [
        { key: "chat", icon: "md:chat", label: "聊天" },
        { key: "history", icon: "md:history", label: "历史" },
        { key: "settings", icon: "md:tune", label: "设置" },
      ],
      providers: loadProviders() as Provider[],
      activeProviderId: loadActiveProviderId(),
      sessions: loadSessions() as ChatSession[],
      sessionId: "",
      messages: [] as Msg[],
      reasoningText: "",
      draft: "",
      busy: false,
      scanning: false,
      effort: settings.effort || "",
      abortController: null as any,
      offScan: null as null | (() => void),
      listening: false,
      editingId: "",
      fetchingModels: false,
      settingsTip: "",
      form: { name: "", baseUrl: "", apiKey: "", api: "chat", modelsText: "" } as {
        name: string; baseUrl: string; apiKey: string; api: "chat" | "responses"; modelsText: string;
      },
    };
  },
  computed: {
    activeProvider(): Provider | null {
      return (this as any).providers.find((p: Provider) => p.id === (this as any).activeProviderId) || null;
    },
    headerTitle(): string {
      if ((this as any).tab === "settings") return "设置";
      if ((this as any).tab === "history") return "历史会话";
      const s = (this as any).sessions.find((x: ChatSession) => x.id === (this as any).sessionId);
      return s ? s.title.slice(0, 14) : "PenChat";
    },
    subtitleText(): string {
      return (this as any).activeProvider ? (this as any).activeProvider.name : "未配置模型";
    },
    modelChipLabel(): string {
      return (this as any).activeProvider?.activeModel?.split("/").pop()?.slice(0, 12) || "无模型";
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
    onTab(key: string) {
      const self = this as any;
      self.tab = key;
      if (key === "history") self.sessions = loadSessions();
      if (key === "settings") self.loadFormForProvider(self.activeProvider);
    },
    onNameInput(v: string) { (this as any).form.name = v; },
    onUrlInput(v: string) { (this as any).form.baseUrl = v; },
    onKeyInput(v: string) { (this as any).form.apiKey = v; },
    onModelsInput(v: string) { (this as any).form.modelsText = v; },
    onInput(v: any) { (this as any).draft = typeof v === "string" ? v : (v?.target?.value ?? ""); },
    loadFormForProvider(p: Provider | null) {
      const self = this as any;
      if (p) {
        self.editingId = p.id;
        self.form = { name: p.name, baseUrl: p.baseUrl, apiKey: p.apiKey, api: p.api, modelsText: p.models.join(", ") };
      } else {
        self.editingId = "";
        self.form = { name: "", baseUrl: "", apiKey: "", api: "chat", modelsText: "" };
      }
      self.settingsTip = "";
    },
    selectProvider(id: string) {
      const self = this as any;
      self.activeProviderId = id;
      saveActiveProviderId(id);
      const p = self.activeProvider;
      self.loadFormForProvider(p);
    },
    saveForm() {
      const self = this as any;
      const f = self.form;
      if (!f.baseUrl.trim() || !f.apiKey.trim()) {
        self.settingsTip = "请填写 Base URL 与 API Key";
        return;
      }
      const models = f.modelsText.split(",").map((s: string) => s.trim()).filter(Boolean);
      if (!models.length) {
        self.settingsTip = "请至少填写一个模型 ID";
        return;
      }
      let id = self.editingId || uid("prov");
      const next: Provider = {
        id,
        name: f.name.trim() || f.baseUrl.slice(0, 16),
        baseUrl: f.baseUrl.trim(),
        apiKey: f.apiKey.trim(),
        api: f.api,
        models,
        activeModel: models[0],
      };
      const list = self.providers.filter((p: Provider) => p.id !== id);
      if (self.editingId) {
        const old = self.providers.find((p: Provider) => p.id === id);
        if (old) next.activeModel = old.activeModel && models.includes(old.activeModel) ? old.activeModel : models[0];
      }
      list.unshift(next);
      self.providers = list;
      self.activeProviderId = id;
      self.editingId = id;
      saveProviders(list);
      saveActiveProviderId(id);
      self.settingsTip = "已保存 Provider（" + next.models.length + " 个模型）";
      toast("已保存 Provider");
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
    async onFetchModels() {
      const self = this as any;
      self.fetchingModels = true;
      self.settingsTip = "正在获取模型列表…";
      try {
        const p: Provider = {
          id: "tmp", name: "tmp", baseUrl: self.form.baseUrl, apiKey: self.form.apiKey, api: self.form.api, models: [], activeModel: "",
        };
        const models = await listModels(p);
        if (models.length) self.form.modelsText = models.join(", ");
        self.settingsTip = "获取到 " + models.length + " 个模型";
      } catch (e: any) {
        self.settingsTip = "拉取失败：" + (e?.message || String(e));
      } finally {
        self.fetchingModels = false;
      }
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
    resetForm() {
      (this as any).loadFormForProvider(null);
    },
    setEffort(v: string) {
      const self = this as any;
      self.effort = v;
      saveSettings({ autoSendImage: true, effort: v });
    },
    cycleModel() {
      const self = this as any;
      const p: Provider | null = self.activeProvider;
      if (!p || p.models.length < 2) return;
      const idx = p.models.indexOf(p.activeModel);
      const nextModel = p.models[(idx + 1) % p.models.length];
      p.activeModel = nextModel;
      saveProviders(self.providers);
      toast("已切换模型：" + nextModel);
    },
    newChat() {
      const self = this as any;
      self.sessionId = "";
      self.messages = [];
      self.reasoningText = "";
      self.tab = "chat";
    },
    openSession(id: string) {
      const self = this as any;
      const s = self.sessions.find((x: ChatSession) => x.id === id);
      if (s) {
        self.sessionId = s.id;
        self.messages = s.messages.slice();
        self.reasoningText = "";
        self.tab = "chat";
      }
    },
    clearSession() {
      const self = this as any;
      if (self.sessionId) deleteSession(self.sessionId);
      self.sessionId = "";
      self.messages = [];
      self.sessions = loadSessions();
      self.reasoningText = "";
      toast("已清空当前会话");
    },
    startScanListener() {
      const self = this as any;
      if (self.listening) return;
      self.offScan = onScanResult((ev) => {
        if (!ev || !ev.text) return;
        if (self.scanning) {
          self.scanning = false;
          // 开启“笔尖扫”按钮时：识别结果作为问题发送
          self.handleScanText(ev.text, ev.imagePath || "");
        } else {
          // 默认：结果填入输入框
          self.draft = (self.draft ? self.draft + "\n" : "") + ev.text;
          toast("扫描文字已填入输入框");
        }
      });
      self.listening = true;
    },
    stopScanListener() {
      const self = this as any;
      if (self.offScan) self.offScan();
      self.offScan = null;
      self.listening = false;
    },
    async toggleScanListen() {
      const self = this as any;
      // 原厂固件下 OpenFalcon 只在 IME 打开时才捕获笔尖 OCR（宿主逻辑 isImeActive），
      // 所以点“笔尖扫”直接打开官方输入法让用户在键盘里划扫。
      self.scanning = true;
      toast("正在打开输入法，请在键盘内用笔尖划扫");
      try {
        const { openIme } = await import("@openfalcon/sdk");
        const res = await openIme({
          text: self.draft || "",
          placeholder: "用笔尖扫描或输入",
          inputType: "text",
          keyboardMode: "pinyin26",
          maxLength: 2000,
        });
        if (res && res.text !== undefined) self.draft = res.text;
      } catch (e: any) {
        toast("打开输入法失败：" + (e?.message || String(e)));
      } finally {
        self.scanning = false;
      }
    },
    async onVoiceButton() {
      // 语音同样优先走官方 IME 的麦克风；并尝试直接请求 asr 模块双保险
      const self = this as any;
      try {
        const { getNativeModule } = await import("@openfalcon/sdk");
        const asr = getNativeModule("asr");
        if (asr && asr.start) {
          await asr.start({});
          toast("已开始语音输入，请说话…");
        }
      } catch {
        // 忽略，交给下方 openIme 语音兜底
      }
      await self.toggleScanListen();
    },
    onScanButton() {
      (this as any).toggleScanListen();
    },
    handleScanText(text: string, imagePath: string) {
      if (imagePath) text = "[扫描图片] " + text;
      (this as any).sendQuestion(text);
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
    sendQuestion(text: string) {
      const self = this as any;
      const p: Provider | null = self.activeProvider;
      if (!p) {
        toast("请先到“设置”添加 Provider");
        self.tab = "settings";
        return;
      }
      if (!p.activeModel) {
        toast("请在 Provider 中配置模型");
        self.tab = "settings";
        return;
      }
      self.stopStreaming();
      const userMsg: Msg = { id: uid("u"), role: "user", text, status: "ok", at: Date.now() };
      self.messages.push(userMsg);

      let sid = self.sessionId;
      if (!sid) {
        sid = uid("sess");
        self.sessionId = sid;
      }
      const history = self.messages
        .filter((m: Msg) => m.status === "ok" && m.text)
        .map((m: Msg) => ({ role: m.role, text: m.text }));

      const aiMsg: Msg = { id: uid("a"), role: "assistant", text: "", status: "ok", at: Date.now() };
      self.messages.push(aiMsg);
      self.reasoningText = "";
      self.busy = true;

      const AC = (globalThis as any).AbortController;
      const ctrl = AC ? new AC() : { signal: undefined, abort: () => {} };
      self.abortController = ctrl;

      let lastMsg: Msg = aiMsg;
      streamChat(p, history, { effort: self.effort, signal: ctrl.signal }, {
        onText: (delta) => {
          self.messages = self.messages.map((m: Msg) => (m.id === lastMsg.id ? { ...m, text: m.text + delta } : m));
          lastMsg = self.messages.find((m: Msg) => m.id === aiMsg.id) || lastMsg;
        },
        onReasoning: (delta) => {
          self.reasoningText = (self.reasoningText + delta).slice(-2000);
        },
        onDone: () => {
          self.busy = false;
          self.persistSession(sid, text);
        },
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
        messages: self.messages,
      };
      saveSession(s);
      self.sessions = loadSessions();
    },
  },
});
</script>

<style>
.pageScroller {
  flex: 1;
  height: 220px;
  min-height: 0;
  width: 100%;
}
.chatPage {
  display: flex;
  flex-direction: column;
  flex: 1;
  flex: 1;
  height: 220px;
  min-height: 0;
  width: 100%;
}
.chatScroll {
  flex: 1;
  height: 166px;
  min-height: 0;
  padding: 6spx 12spx;
}
.msgRowUser {
  display: flex;
  flex-direction: row;
  justify-content: flex-end;
  margin-bottom: 6spx;
}
.msgRowAi {
  display: flex;
  flex-direction: row;
  justify-content: flex-start;
  margin-bottom: 6spx;
}
.bubbleUser {
  max-width: 78%;
  padding: 6spx 10spx;
  border-radius: 12spx;
  background-color: #2563EB;
}
.bubbleAi {
  max-width: 84%;
  padding: 6spx 10spx;
  border-radius: 12spx;
  background-color: #27272A;
}
.roleTag {
  font-size: 11spx;
  color: #93C5FD;
  margin-bottom: 2spx;
}
.imageTag {
  font-size: 12spx;
  color: #FBBF24;
}
.msgText {
  font-size: 14spx;
  color: #F4F4F5;
  line-height: 20spx;
}
.reasonBox {
  margin: 4spx 0 8spx 0;
  padding: 6spx 10spx;
  background-color: #1F1D2B;
  border-radius: 8spx;
}
.reasonLabel {
  font-size: 11spx;
  color: #A78BFA;
  margin-bottom: 2spx;
}
.reasonText {
  font-size: 12spx;
  color: #C4B5FD;
  lines: 3;
}
.inputRow {
  display: flex;
  flex-direction: row;
  padding: 4spx 10spx;
  height: 50px;
}
.inputGrow {
  flex: 1;
}
.rowBetween {
  display: flex;
  flex-direction: row;
  align-items: center;
  justify-content: space-between;
}
.secTitle {
  font-size: 13px;
  font-weight: 700;
  color: #E4E4E7;
  padding: 10px 12px 4px 12px;
}
.itemTitle {
  font-size: 15px;
  font-weight: 700;
  color: #FFFFFF;
}
.itemMeta {
  font-size: 11px;
  color: #93C5FD;
}
.itemSub {
  font-size: 11px;
  color: #A1A1AA;
  margin-top: 3px;
}
.chipWrap {
  display: flex;
  flex-direction: row;
  flex-wrap: wrap;
  gap: 6px;
  margin-top: 6px;
}
.formBox {
  display: flex;
  flex-direction: column;
  width: 860px;
  background-color: #18181B;
  border-radius: 10px;
  padding: 10px;
  margin: 4px 10px;
}
.cardHead {
  display: flex;
  flex-direction: column;
  gap: 4px;
  width: 100%;
  padding: 4px;
}
.titleRowBetween {
  display: flex;
  flex-direction: row;
  align-items: center;
  justify-content: space-between;
}
.cardTitle {
  font-size: 14px;
  font-weight: 700;
  color: #FFFFFF;
}
.cardSub {
  font-size: 11px;
  color: #A1A1AA;
}
.cardSub3 {
  font-size: 12spx;
  color: #D4D4D8;
}
.btnRow {
  display: flex;
  flex-direction: row;
  align-items: center;
  gap: 8spx;
  flex-wrap: wrap;
  margin-top: 4spx;
}
.tipBar {
  padding: 4px 8px;
}
.tipText {
  font-size: 12px;
  color: #A1A1AA;
}
.topBarBtns {
  padding: 6spx 8spx;
}
</style>
