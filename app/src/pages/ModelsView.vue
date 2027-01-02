<template>
  <div class="pageRoot" :style="tBg">
    <div class="pageHeader" :style="[tBg, { borderColor: t.border }]">
      <div class="backBtn" :style="tCard" @click="emit('back')"><text class="backTxt" :style="tText">‹</text></div>
      <text class="pageTitle" :style="tText">{{ headerTitle }}</text>
      <text v-if="view === 'providerList'" class="addLink" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="startNewProvider">+ 添加渠道</text>
      <text v-else-if="view === 'providerDetail'" class="addLink" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="saveProvider">保存</text>
      <text v-else-if="view === 'modelEdit'" class="addLink" :style="{ backgroundColor: t.accentSoft, color: t.accent }" @click="saveModel">保存模型</text>
    </div>

    <!-- Provider 列表（对齐原应用模型管理首页） -->
    <scroller v-if="view === 'providerList'" class="listArea" scrollDirection="vertical">
      <div v-for="p in providers" :key="p.id" class="provCard" :style="[tSurface, { backgroundColor: t.surface }, { borderColor: t.border }]" @click="openProvider(p)">
        <div class="rowBetween">
          <text class="provName" :style="tText">{{ p.name }}</text>
          <text class="provTag" :style="{ backgroundColor: t.accentSoft, color: t.accent }">{{ apiLabel(p.api) }}</text>
        </div>
        <text class="provUrl" :style="tSub">{{ p.baseUrl }}</text>
        <text class="provSub" :style="tSub">密钥：{{ maskKey(p.apiKey) }} · 已添加模型 {{ (p.modelConfigs || []).length }} 个</text>
        <text class="provSub" :style="{ color: t.sub }" v-if="p.meta && p.meta.balanceVendor">余额查询：{{ p.meta.balanceVendor }}</text>
      </div>
      <text v-if="!providers.length" class="tipText" :style="{ color: t.accent }">暂无渠道，点右上角“添加渠道”配置</text>
    </scroller>

    <!-- Provider 详情工作区（对齐原应用一页表单） -->
    <scroller v-else-if="view === 'providerDetail'" class="listArea" scrollDirection="vertical">
      <text class="secTitle" :style="{ color: t.sub }">基本信息</text>
      <div class="formCard" :style="[tSurface, { backgroundColor: t.surface }, { borderColor: t.border }]">
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="pf.name" label="名称" placeholder="渠道名称" @input="pf.name = $event" />
        <text class="lbl" :style="tSub">接口类型</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.api === 'responses' }" @click="pf.api = 'responses'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.api === 'responses' }">Responses</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.api === 'chat' }" @click="pf.api = 'chat'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.api === 'chat' }">Chat Completions</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.api === 'anthropic' }" @click="pf.api = 'anthropic'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.api === 'anthropic' }">Anthropic Messages</text></div>
        </div>
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="pf.baseUrl" label="Base URL" placeholder="https://api.example.com/v1" @input="pf.baseUrl = $event" />
        <div class="keyBox" :style="[tCard, { backgroundColor: t.card }]">
          <div class="rowBetween">
            <text class="keyText" :style="tSub">API Key：{{ keyVisible ? pf.apiKey : maskKey(pf.apiKey) }}</text>
            <text class="linkTxt" :style="{ color: t.accent }" @click="keyVisible = !keyVisible">{{ keyVisible ? '隐藏' : '显示' }}</text>
          </div>
          <div class="btnRow">
            <div class="rkBtn" :style="tCard" @click="editKey"><text class="rkBtnText" :style="tText">修改密钥</text></div>
            <div class="rkBtn rkBtnFlat" @click="pf.apiKey = ''"><text class="rkBtnText" :style="tText">清除</text></div>
          </div>
        </div>
        <text class="lbl" :style="tSub">余额查询厂商</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" v-for="bv in balanceVendors" :key="bv.v" :class="{ 'rkChipOn': pf.balanceVendor === bv.v }" @click="pf.balanceVendor = bv.v"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.balanceVendor === bv.v }">{{ bv.l }}</text></div>
        </div>
      </div>

      <text class="secTitle" :style="{ color: t.sub }">模型列表（{{ draftModels.length }}）</text>
      <div class="formCard" :style="[tSurface, { backgroundColor: t.surface }, { borderColor: t.border }]">
        <div class="btnRow">
          <div class="rkBtn" :style="tCard" @click="fetchCandidates"><text class="rkBtnText" :style="tText">拉取候选模型</text></div>
          <div class="rkBtn rkBtnOutline" @click="manualModelModal"><text class="rkBtnText" :style="tText">手动添加</text></div>
        </div>
        <text v-if="fetchTip" class="tipText" :style="{ color: t.accent }">{{ fetchTip }}</text>
        <div v-if="candidates.length" class="candBox" :style="[tCard, { backgroundColor: t.card }]">
          <text class="lbl" :style="tSub">候选（勾选后点“添加所选”）：</text>
          <div class="btnRow">
            <div class="rkBtn rkBtnPrimary" @click="addPicked"><text class="rkBtnText rkBtnTextLight">{{ '添加所选(' + pickedList.length + ')' }}</text></div>
            <div class="rkBtn rkBtnOutline" @click="pickAll(true)"><text class="rkBtnText" :style="tText">全选</text></div>
            <div class="rkBtn rkBtnFlat" @click="candidates = []"><text class="rkBtnText" :style="tText">清空候选</text></div>
          </div>
          <div v-for="m in candidates" :key="m" class="candRow" :style="{ borderColor: t.border }" @click="togglePick(m)">
            <text class="candCheck" :style="{ color: t.accent }">{{ pickedMap[m] ? '■' : '□' }}</text>
            <text class="candName" :style="tText">{{ m }}</text>
          </div>
        </div>
        <div v-for="m in draftModels" :key="m.id" class="modelRow" :style="[tCard, { backgroundColor: t.card }]">
          <div class="modelRowMain" @click="openModel(m)">
            <text class="mName" :style="tText">{{ m.displayName || m.name }}</text>
            <text class="mSub" :style="tSub">{{ m.name }} · 窗口 {{ m.contextBudget }} · {{ m.enabled ? '已启用' : '已停用' }}</text>
          </div>
          <text class="mDel" :style="{ color: t.danger }" @click="removeDraftModel(m.id)">移除</text>
        </div>
      </div>

      <text class="secTitle" :style="{ color: t.sub }">更多连接选项</text>
      <div class="formCard" :style="[tSurface, { backgroundColor: t.surface }, { borderColor: t.border }]">
        <text class="lbl" :style="tSub">默认推理强度</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" v-for="ef in ['api_default','none','low','medium','high','max']" :key="ef" :class="{ 'rkChipOn': pf.defaultEffort === ef }" @click="pf.defaultEffort = ef"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.defaultEffort === ef }">{{ ef }}</text></div>
        </div>
        <text class="lbl" :style="tSub">API 兼容模式与超时（秒）</text>
        <div class="btnRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.compatEnabled }" @click="pf.compatEnabled = !pf.compatEnabled"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.compatEnabled }">{{ '强制兼容：' + (pf.compatEnabled ? '开' : '关') }}</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.compatStreaming }" @click="pf.compatStreaming = !pf.compatStreaming"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.compatStreaming }">{{ '流式：' + (pf.compatStreaming ? '开' : '关') }}</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.compatUsage }" @click="pf.compatUsage = !pf.compatUsage"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.compatUsage }">{{ '用量统计：' + (pf.compatUsage ? '开' : '关') }}</text></div>
        </div>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" v-for="ts in [60, 120, 600, 1800]" :key="ts" :class="{ 'rkChipOn': pf.timeoutSeconds === ts }" @click="pf.timeoutSeconds = ts"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.timeoutSeconds === ts }">{{ ts + 's' }}</text></div>
        </div>
        <template v-if="pf.api === 'anthropic'">
          <text class="lbl" :style="tSub">Anthropic 鉴权头与版本</text>
          <div class="chipRow">
            <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.anthAuth === 'x-api-key' }" @click="pf.anthAuth = 'x-api-key'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.anthAuth === 'x-api-key' }">x-api-key</text></div>
            <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.anthAuth === 'bearer' }" @click="pf.anthAuth = 'bearer'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.anthAuth === 'bearer' }">Bearer</text></div>
          </div>
        </template>
        <text class="lbl" :style="tSub">厂商思考参数适配</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" v-for="ad in ['auto','standard','deepseek','qwen','glm','kimi','minimax']" :key="ad" :class="{ 'rkChipOn': pf.modelAdapter === ad }" @click="pf.modelAdapter = ad"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.modelAdapter === ad }">{{ ad }}</text></div>
        </div>
      </div>

      <div class="bottomSaveBar">
        <div class="rkBtn rkBtnPrimary" @click="saveProvider"><text class="rkBtnText rkBtnTextLight">保存渠道与模型</text></div>
        <div class="rkBtn rkBtnOutline" v-if="editingProviderId" @click="deleteProvider"><text class="rkBtnText" :style="tText">删除渠道</text></div>
      </div>
    </scroller>

    <!-- 模型详情编辑页（对齐原应用模型设置页） -->
    <scroller v-else class="listArea" scrollDirection="vertical">
      <div class="formCard" :style="[tSurface, { backgroundColor: t.surface }, { borderColor: t.border }]">
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="mf.name" label="模型 ID（API 调用名）" @input="mf.name = $event" />
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="mf.displayName" label="显示名称" placeholder="留空则用模型 ID" @input="mf.displayName = $event" />
        <div class="btnRow">
          <div class="rkBtn" :style="tCard" @click="autofillFacts"><text class="rkBtnText" :style="tText">★ 能力库自动填充</text></div>
          <text v-if="mf.catalogHit" class="tipText" :style="{ color: t.accent }">{{ mf.catalogHit }}</text>
        </div>
        <text class="lbl" :style="tSub">最大上下文（tokens，当前 {{ mf.contextBudget }}）</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" v-for="c in [8192, 16384, 32768, 65536, 131072, 200000, 1000000]" :key="c" :class="{ 'rkChipOn': mf.contextBudget === c }" @click="mf.contextBudget = c"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.contextBudget === c }">{{ c >= 1000 ? (c/1000)+'k' : c }}</text></div>
        </div>
        <text class="lbl" :style="tSub">思考模式与公开总结</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': mf.reasoning }" @click="mf.reasoning = !mf.reasoning"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.reasoning }">{{ '思考能力：' + (mf.reasoning ? '支持' : '关闭') }}</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': mf.summary }" @click="mf.summary = !mf.summary"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.summary }">{{ '公开总结：' + (mf.summary ? '开' : '关') }}</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': mf.disableReasoning }" @click="mf.disableReasoning = !mf.disableReasoning"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.disableReasoning }">{{ '可关闭思考：' + (mf.disableReasoning ? '是' : '否') }}</text></div>
        </div>
        <text class="lbl" :style="tSub">支持的思考档位（点选切换）</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" v-for="ef in allEfforts" :key="ef" :class="{ 'rkChipOn': mf.efforts.indexOf(ef) >= 0 }" @click="toggleEffortChip(ef)"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.efforts.indexOf(ef) >= 0 }">{{ ef }}</text></div>
        </div>
        <text class="lbl" :style="tSub">图片输入（视觉）与工具调用</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': mf.vision }" @click="mf.vision = !mf.vision"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.vision }">{{ '图片输入：' + (mf.vision ? '支持' : '不支持') }}</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': mf.toolSupport === 'auto' }" @click="mf.toolSupport = 'auto'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.toolSupport === 'auto' }">工具:auto</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': mf.toolSupport === 'supported' }" @click="mf.toolSupport = 'supported'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.toolSupport === 'supported' }">工具:支持</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': mf.toolSupport === 'unsupported' }" @click="mf.toolSupport = 'unsupported'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.toolSupport === 'unsupported' }">工具:不支持</text></div>
        </div>
        <text class="lbl" :style="tSub">状态与启用</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': mf.enabled }" @click="mf.enabled = !mf.enabled"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': mf.enabled }">{{ mf.enabled ? '已启用' : '已停用' }}</text></div>
        </div>
      </div>
      <div class="bottomSaveBar">
        <div class="rkBtn rkBtnPrimary" @click="saveModel"><text class="rkBtnText rkBtnTextLight">保存模型</text></div>
      </div>
    </scroller>
  </div>
</template>

<script lang="ts">
import { openIme, toast } from "@openfalcon/sdk";
import { themeMixin } from "../lib/theme";
import { listModels } from "../lib/api";
import { matchModelFacts } from "../lib/catalog";
import { saveProviderFull, deleteProvider as dbDeleteProvider, saveModelRow, loadProviders } from "../lib/db";
import type { Provider, ModelConfig } from "../lib/types";
import { uid } from "../lib/service";
import RkTextField from "../components/RkTextField.vue";

export default {
  name: "ModelsView",
  components: {RkTextField},
  mixins: [themeMixin],
  props: { providers: { type: Array, default: () => [] }, theme: { type: String, default: "light" } },
  data() {
    return {
      view: "providerList", // providerList | providerDetail | modelEdit
      editingProviderId: "",
      pf: {
        name: "", api: "chat", baseUrl: "", apiKey: "", balanceVendor: "",
        defaultEffort: "api_default", compatEnabled: false, compatStreaming: true, compatUsage: true, timeoutSeconds: 600,
        anthAuth: "x-api-key", modelAdapter: "auto",
      },
      draftModels: [] as ModelConfig[],
      keyVisible: false,
      fetching: false,
      fetchTip: "",
      candidates: [] as string[],
      pickedMap: {} as Record<string, boolean>,
      balanceVendors: [
        { v: "", l: "不查询" }, { v: "deepseek", l: "DeepSeek" }, { v: "kimi", l: "Kimi" },
        { v: "siliconflow", l: "硅基流动" }, { v: "302ai", l: "302.AI" },
      ],
      editingModelId: "",
      mf: {
        id: "", providerId: "", name: "", displayName: "", contextBudget: 16384,
        reasoning: true, efforts: ["low", "medium", "high"] as string[], summary: true, disableReasoning: true,
        vision: false, toolSupport: "auto", enabled: true, isDefault: false, maxOutputTokens: undefined as number | undefined, catalogHit: "",
      },
      allEfforts: ["none", "minimal", "low", "medium", "high", "xhigh", "max"],
    };
  },
  computed: {
    dark(): boolean { return this.theme === "dark"; },
    headerTitle(): string {
      if (this.view === "providerList") return "模型管理";
      if (this.view === "providerDetail") return this.editingProviderId ? "渠道详情" : "新增渠道";
      return "模型设置";
    },
    pickedList(): string[] {
      return this.candidates.filter((c) => this.pickedMap[c] && !this.draftModels.some((m) => m.name === c));
    },
  },
  methods: {
    emit(n: string, p?: any) { this.$emit(n, p); },
    apiLabel(api: string): string { return api === "responses" ? "Responses" : api === "anthropic" ? "Anthropic" : "Chat"; },
    maskKey(k: string): string {
      if (!k) return "••••••••";
      return "••••••••" + k.slice(-4);
    },
    openProvider(p: Provider) {
      this.editingProviderId = p.id;
      const meta = p.meta || {};
      const comp = meta.compatibility || {};
      this.pf = {
        name: p.name, api: p.api, baseUrl: p.baseUrl, apiKey: p.apiKey,
        balanceVendor: meta.balanceVendor || "",
        defaultEffort: meta.defaultEffort || "api_default",
        compatEnabled: Boolean(comp.enabled), compatStreaming: comp.streaming !== false, compatUsage: comp.usage !== false,
        timeoutSeconds: meta.timeoutSeconds || 600,
        anthAuth: meta.anthropic?.authHeader || "x-api-key",
        modelAdapter: meta.modelAdapter || "auto",
      } as any;
      this.draftModels = (p.modelConfigs || []).map((m) => ({ ...m }));
      this.candidates = []; this.fetchTip = ""; this.keyVisible = false;
      this.view = "providerDetail";
    },
    startNewProvider() {
      this.editingProviderId = "";
      this.pf = { name: "", api: "chat", baseUrl: "", apiKey: "", balanceVendor: "", defaultEffort: "api_default", compatEnabled: false, compatStreaming: true, compatUsage: true, timeoutSeconds: 600, anthAuth: "x-api-key", modelAdapter: "auto" } as any;
      this.draftModels = []; this.candidates = []; this.fetchTip = "";
      this.view = "providerDetail";
    },
    async editKey() {
      try {
        const res = await openIme({ text: "", placeholder: "输入新密钥（留空不修改）", inputType: "password", keyboardMode: "default", maxLength: 256 } as any);
        if (res && res.confirmed && res.text.trim()) { this.pf.apiKey = res.text.trim(); toast("密钥已填入，点保存生效"); }
      } catch (e: any) { toast("无法打开输入法: " + (e?.message || e)); }
    },
    manualModelModal() {
      const self = this as any;
      self.$emit("promptModal", {
        title: "手动添加模型 ID", body: "支持逗号分隔多个模型 ID", inputPlaceholder: "如 qwen/qwen4-35b-a3b", inputType: "text",
        onConfirm: (val: string) => {
          const ids = String(val || "").split(/[,，\n]/).map((s) => s.trim()).filter(Boolean);
          for (const id of ids) self.addDraftModelById(id);
          toast("已加入 " + ids.length + " 个模型（保存渠道后生效）");
        },
      });
    },
    addDraftModelById(id: string): ModelConfig {
      if (this.draftModels.some((m) => m.name === id)) return this.draftModels.find((m) => m.name === id)!;
      const facts = matchModelFacts(id, this.pf.api as any);
      const mc: ModelConfig = {
        id: uid("mc"), providerId: this.editingProviderId || "draft", name: id, displayName: id.split("/").pop() || id,
        contextBudget: facts?.contextTokens || 16384, maxInputTokens: null, vision: facts?.images || false,
        reasoning: facts?.reasoning || false, efforts: facts?.efforts?.length ? facts.efforts : ["low", "medium", "high"],
        summary: facts?.summary !== false, disableReasoning: facts ? facts.disableSupported : true,
        toolSupport: "auto", maxOutputTokens: undefined, enabled: true, isDefault: false, meta: { catalogHit: facts ? "已命中能力库" : "默认配置" },
      };
      this.draftModels.push(mc);
      return mc;
    },
    async fetchCandidates() {
      const p: Provider = { id: "tmp", name: "tmp", api: this.pf.api as any, baseUrl: this.pf.baseUrl, apiKey: this.pf.apiKey, enabled: true, models: [] };
      this.fetching = true; this.fetchTip = "正在从网关获取模型列表…";
      try {
        const list = await listModels(p);
        this.candidates = list; this.pickedMap = {};
        this.fetchTip = list.length ? `获取到 ${list.length} 个候选模型，请勾选后点“添加所选”（不会自动全部添加）` : "网关返回 0 个模型";
      } catch (e: any) {
        this.fetchTip = "获取失败：" + (e?.message || String(e));
      } finally { this.fetching = false; }
    },
    togglePick(m: string) { this.pickedMap = { ...this.pickedMap, [m]: !this.pickedMap[m] }; },
    pickAll(on: boolean) {
      const map: Record<string, boolean> = {};
      for (const m of this.candidates) map[m] = on;
      this.pickedMap = map;
    },
    addPicked() {
      let n = 0;
      for (const m of this.pickedList) { this.addDraftModelById(m); n++; }
      this.candidates = this.candidates.filter((m) => this.pickedList.indexOf(m) < 0 || this.draftModels.findIndex((d) => d.name === m) < 0);
      this.candidates = [];
      this.fetchTip = `已加入 ${n} 个模型到草稿（保存渠道后生效）`;
      toast("已加入 " + n + " 个模型");
    },
    removeDraftModel(id: string) {
      this.draftModels = this.draftModels.filter((m) => m.id !== id);
    },
    openModel(m: ModelConfig) {
      this.editingModelId = m.id;
      this.mf = {
        id: m.id, providerId: m.providerId, name: m.name, displayName: m.displayName,
        contextBudget: m.contextBudget, reasoning: m.reasoning, efforts: m.efforts.slice(), summary: m.summary,
        disableReasoning: m.disableReasoning, vision: m.vision, toolSupport: m.toolSupport, enabled: m.enabled, isDefault: m.isDefault,
        maxOutputTokens: m.maxOutputTokens || undefined, catalogHit: m.meta?.catalogHit || "",
      } as any;
      this.view = "modelEdit";
    },
    toggleEffortChip(ef: string) {
      const arr = this.mf.efforts.slice();
      const idx = arr.indexOf(ef);
      if (idx >= 0) { if (arr.length > 1) arr.splice(idx, 1); } else arr.push(ef);
      this.mf.efforts = arr;
    },
    autofillFacts() {
      const f = matchModelFacts(this.mf.name, this.pf.api as any);
      if (!f) { toast("能力库未命中该模型，保留手动设置"); this.mf.catalogHit = "未命中能力库（可手动配置）"; return; }
      this.mf.contextBudget = f.contextTokens || this.mf.contextBudget;
      this.mf.reasoning = f.reasoning;
      this.mf.vision = f.images || this.mf.vision;
      if (f.efforts.length) this.mf.efforts = f.efforts;
      this.mf.summary = f.summary || true;
      this.mf.disableReasoning = f.disableSupported;
      this.mf.catalogHit = "已匹配能力库规则（上下文 " + this.mf.contextBudget + "）";
      toast("已用能力库填充参数");
    },
    saveModel() {
      const m: ModelConfig = {
        id: this.mf.id || uid("mc"), providerId: this.editingProviderId || "draft",
        name: this.mf.name.trim(), displayName: this.mf.displayName.trim() || this.mf.name.trim(),
        contextBudget: this.mf.contextBudget, maxInputTokens: null, vision: this.mf.vision,
        reasoning: this.mf.reasoning, efforts: this.mf.efforts, summary: this.mf.summary,
        disableReasoning: this.mf.disableReasoning, toolSupport: this.mf.toolSupport, maxOutputTokens: this.mf.maxOutputTokens || null,
        enabled: this.mf.enabled, isDefault: this.mf.isDefault, meta: { catalogHit: this.mf.catalogHit },
      };
      if (!m.name) { toast("模型 ID 不能为空"); return; }
      const idx = this.draftModels.findIndex((x) => x.id === this.editingModelId || x.name === m.name);
      if (idx >= 0) { m.id = this.draftModels[idx].id; this.draftModels.splice(idx, 1, m); this.draftModels = this.draftModels.slice(); }
      else this.draftModels.push(m);
      // 若当前已在已保存 Provider 下直接保存，同步写库
      if (this.editingProviderId && this.draftModels.every((dm) => dm.providerId === this.editingProviderId)) {
        const prov = (this.providers as Provider[]).find((p) => p.id === this.editingProviderId);
        if (prov) { saveProviderFull({ ...prov, modelConfigs: this.draftModels }); this.emit("reload"); }
      }
      this.view = "providerDetail";
    },
    saveProvider() {
      const pf = this.pf as any;
      if (!pf.baseUrl.trim() || !pf.apiKey.trim()) { toast("请填写 Base URL 与 API Key"); return; }
      const id = this.editingProviderId || uid("prov");
      const old = (this.providers as Provider[]).find((p) => p.id === id);
      const next: Provider = {
        id, name: pf.name.trim() || pf.baseUrl.slice(0, 18), api: pf.api, baseUrl: pf.baseUrl.trim(), apiKey: pf.apiKey.trim(),
        enabled: true, models: this.draftModels.map((m) => m.name),
        modelConfigs: this.draftModels.map((m) => ({ ...m, providerId: id })),
        meta: {
          ...(old?.meta || {}),
          defaultEffort: pf.defaultEffort === "api_default" ? "" : pf.defaultEffort,
          balanceVendor: pf.balanceVendor, modelAdapter: pf.modelAdapter, timeoutSeconds: pf.timeoutSeconds,
          compatibility: { enabled: pf.compatEnabled, streaming: pf.compatStreaming, usage: pf.compatUsage, summary: true },
          anthropic: { authHeader: pf.anthAuth, maxTokens: 16384 },
        },
      };
      saveProviderFull(next);
      this.editingProviderId = id;
      this.emit("reload");
      toast("已保存渠道与模型");
      this.view = "providerList";
    },
    deleteProvider() {
      if (!this.editingProviderId) return;
      dbDeleteProvider(this.editingProviderId);
      this.emit("reload");
      this.view = "providerList";
      toast("渠道已删除");
    },
  },
};
</script>

<style>
.pageRoot { display: flex; flex-direction: column; width: 960px; height: 266px; background-color: #F7F3EB; }
.pageHeader { flex-direction: row; align-items: center; height: 48px; padding: 0 10px; border-bottom-width: 1px; border-bottom-color: #E9E4DA; }
.backBtn { width: 44px; height: 44px; border-radius: 22px; background-color: #EFEAE0; align-items: center; justify-content: center; margin-right: 8px; }
.backTxt { font-size: 26px; color: #201B16; margin-top: -2px; }
.pageTitle { font-size: 16px; font-weight: 700; color: #201B16; flex: 1; }
.addLink { font-size: 14px; color: #3B38A5; padding: 10px 16px; background-color: #E5E3FB; border-radius: 14px; }
.listArea { flex: 1; height: 222px; padding: 4px 8px; }
.provCard { background-color: #FFFDF9; border-radius: 16px; padding: 12px; margin-bottom: 6px; border-width: 1px; border-color: #E9E4DA; }
.rowBetween { flex-direction: row; align-items: center; justify-content: space-between; }
.provName { font-size: 15px; font-weight: 700; color: #201B16; }
.provTag { font-size: 13px; color: #3B38A5; background-color: #E5E3FB; padding: 2px 8px; border-radius: 10px; }
.provUrl { font-size: 13px; color: #7A7267; margin-top: 3px; }
.provSub { font-size: 13px; color: #7A7267; margin-top: 2px; }
.secTitle { font-size: 13px; font-weight: 700; color: #7A7267; padding: 6px 4px 3px 4px; }
.formCard { background-color: #FFFDF9; border-radius: 16px; padding: 12px; margin-bottom: 8px; border-width: 1px; border-color: #E9E4DA; }
.lbl { font-size: 13px; color: #7A7267; margin-top: 4px; margin-bottom: 3px; }
.chipRow { flex-direction: row; flex-wrap: wrap; margin-bottom: 4px; }
.btnRow { flex-direction: row; flex-wrap: wrap; align-items: center; margin-top: 4px; }
.keyBox { background-color: #F2EDE3; border-radius: 8px; padding: 6px; margin-top: 6px; }
.keyText { font-size: 13px; color: #4A443B; }
.linkTxt { font-size: 13px; color: #5B57D6; padding: 2px 6px; }
.candBox { background-color: #F2EDE3; border-radius: 8px; padding: 6px; margin-top: 6px; }
.candRow { flex-direction: row; align-items: center; padding: 10px 8px; border-bottom-width: 1px; border-bottom-color: #E9E4DA; }
.candCheck { font-size: 14px; color: #5B57D6; margin-right: 8px; width: 20px; }
.candName { font-size: 13px; color: #201B16; flex: 1; }
.modelRow { flex-direction: row; align-items: center; justify-content: space-between; background-color: #F2EDE3; border-radius: 12px; padding: 10px 12px; min-height: 48px; margin-top: 6px; }
.modelRowMain { flex: 1; }
.mName { font-size: 13px; font-weight: 700; color: #201B16; }
.mSub { font-size: 13px; color: #4A443B; margin-top: 2px; }
.mDel { font-size: 13px; color: #B3261E; padding: 4px 8px; }
.tipText { font-size: 13px; color: #3B38A5; margin-top: 4px; padding: 2px 4px; }
.bottomSaveBar { flex-direction: row; padding: 6px 4px 14px 4px; gap: 10px; }
</style>
