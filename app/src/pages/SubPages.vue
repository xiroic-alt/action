<template>
  <div class="pageRoot" :style="tBg">
    <div class="pageHeader" :style="{ backgroundColor: t.bg, borderColor: t.border }">
      <div class="backBtn" :style="tCard" @click="emit('back')"><text class="backTxt" :style="tText">‹</text></div>
      <text class="pageTitle" :style="tText">{{ title }}</text>
    </div>

    <!-- 预设列表与管理 -->
    <scroller v-if="kind === 'presets'" class="listArea" scrollDirection="vertical">
      <div v-for="p in presets" :key="p.id" class="card" :style="{ backgroundColor: t.surface, borderColor: t.border }" @click="editPreset(p)">
        <div class="rowBetween">
          <text class="itemTitle" :style="tText">{{ p.name }} {{ activePresetId === p.id ? '√' : '' }}</text>
          <text class="link" :style="{ color: t.accent }" @click.stop="usePreset(p.id)">{{ activePresetId === p.id ? '使用中' : '设为当前' }}</text>
        </div>
        <text class="itemSub" :style="{ color: t.sub }" :lines="2">{{ p.promptMode === 'clear' ? '（清空提示词）' : (p.prompt || '（继承默认提示词）') }}</text>
        <div class="btnRow">
          <text class="miniLink" :style="{ color: t.accent }" @click.stop="usePreset(p.id)">使用</text>
          <text class="miniLink" :style="{ color: t.accent }" @click.stop="editPreset(p)">编辑</text>
          <text v-if="p.id !== 'default'" class="miniDel" :style="{ color: t.danger }" @click.stop="delPreset(p.id)">删除</text>
        </div>
      </div>
      <div class="formPad"><div class="rkBtn rkBtnPrimary" @click="newPreset"><text class="rkBtnText rkBtnTextLight">+ 新建预设</text></div></div>
      <div v-if="editMode" class="formCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="secLbl" :style="tSub">编辑预设</text>
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="pf.name" label="名称（默认预设不可改名）" @input="pf.name = $event" />
        <text class="secLbl" :style="tSub">提示词模式</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.promptMode === 'inherit' }" @click="pf.promptMode = 'inherit'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.promptMode === 'inherit' }">继承默认</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.promptMode === 'custom' }" @click="pf.promptMode = 'custom'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.promptMode === 'custom' }">自定义</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.promptMode === 'clear' }" @click="pf.promptMode = 'clear'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.promptMode === 'clear' }">清空</text></div>
        </div>
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="pf.prompt" label="提示词内容" :multiline="true" placeholder="输入系统提示词…" @input="pf.prompt = $event" />
        <text class="secLbl" :style="tSub">绑定模型（模型 ID，可选）</text>
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="pf.modelId" placeholder="留空不绑定" @input="pf.modelId = $event" />
        <div class="chipRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.modelWhen === 'empty' }" @click="pf.modelWhen = 'empty'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.modelWhen === 'empty' }">仅在未选模型时</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': pf.modelWhen === 'always' }" @click="pf.modelWhen = 'always'"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.modelWhen === 'always' }">总是覆盖模型</text></div>
        </div>
        <text class="secLbl" :style="tSub">思考强度覆盖</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" v-for="e in ['', 'none', 'low', 'medium', 'high', 'max']" :key="e || 'none0'" :class="{ 'rkChipOn': pf.effort === e }" @click="pf.effort = e"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': pf.effort === e }">{{ e || '默认' }}</text></div>
        </div>
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="pf.compressionModelId" label="压缩上下文专用模型（可选）" @input="pf.compressionModelId = $event" />
        <div class="btnRow"><div class="rkBtn rkBtnPrimary" @click="saveCurrentPreset"><text class="rkBtnText rkBtnTextLight">保存预设</text></div></div>
      </div>
    </scroller>

    <!-- 归档会话 -->
    <scroller v-else-if="kind === 'archives'" class="listArea" scrollDirection="vertical">
      <div v-for="s in archived" :key="s.id" class="card" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="itemTitle" :style="tText">{{ s.title }}</text>
        <text class="itemSub" :style="tSub">{{ s.messageCount }} 条消息</text>
        <div class="btnRow">
          <div class="rkBtn" :style="tCard" @click="viewArchive(s)"><text class="rkBtnText" :style="tText">查看(只读)</text></div>
          <div class="rkBtn rkBtnPrimary" @click="restoreArchive(s)"><text class="rkBtnText rkBtnTextLight">还原</text></div>
          <div class="rkBtn rkBtnOutline" @click="delArchive(s.id)"><text class="rkBtnText" :style="tText">删除</text></div>
        </div>
      </div>
      <text v-if="!archived.length" class="emptyTxt" :style="{ color: t.sub }">暂无归档会话</text>
    </scroller>

    <!-- 只读归档阅读 -->
    <scroller v-else-if="kind === 'archiveChat'" class="listArea" scrollDirection="vertical">
      <div v-for="m in simpleMsgs" :key="m.id" class="msgCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="roleSmall" :style="tAccent">{{ m.role === 'user' ? '用户' : '助手' }}</text>
        <text class="bodyTxt" :style="tSub">{{ m.text }}</text>
      </div>
    </scroller>

    <!-- 跨会话记忆 -->
    <scroller v-else-if="kind === 'memory'" class="listArea" scrollDirection="vertical">
      <div class="formCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <div class="rowBetween">
          <text class="itemTitle" :style="tText">跨会话记忆</text>
          <div class="rkSwitch" :style="tCard" :class="{ 'rkSwitchOn': settings.memoryEnabled }" @click="emit('toggleMemory', (!settings.memoryEnabled))"><div class="rkSwitchKnob"></div></div>
        </div>
        <text class="itemSub" :style="tSub">共 {{ memories.length }} / 64 条。AI 可调用 memory_search 检索、在获得用户明确授权时新增记忆。</text>
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="memInput" label="手动添加一条记忆" placeholder="例如：我喜欢简洁的中文解释" @input="memInput = $event" />
        <div class="btnRow"><div class="rkBtn rkBtnPrimary" @click="addMem"><text class="rkBtnText rkBtnTextLight">添加</text></div></div>
      </div>
      <div v-for="m in memories" :key="m.id" class="card" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <div class="rowBetween">
          <text class="bodyTxt" :style="tSub">{{ m.content }}</text>
          <text class="miniDel" :style="{ color: t.danger }" @click="removeMem(m.id)">删除</text>
        </div>
      </div>
    </scroller>

    <!-- 文生图设置 -->
    <scroller v-else-if="kind === 'imageGen'" class="listArea" scrollDirection="vertical">
      <div class="formCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="secLbl" :style="tSub">文生图服务商（渠道）</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" v-for="p in providers" :key="p.id" :class="{ 'rkChipOn': settings.imageGenProvider === p.id }" @click="patch({ imageGenProvider: p.id })"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': settings.imageGenProvider === p.id }">{{ p.name }}</text></div>
        </div>
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="settings.imageGenModel" label="图片模型 ID" placeholder="如 dall-e-3 / gpt-image-1" @input="patch({ imageGenModel: $event })" />
        <RkTextField :theme="dark ? 'dark' : 'light'" :value="settings.imageGenUrl" label="专用 API 地址（可选，默认用渠道 Base URL）" @input="patch({ imageGenUrl: $event })" />
        <text class="secLbl" :style="tSub">画幅比例</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': settings.imageGenSize === '1024x1024' }" @click="patch({ imageGenSize: '1024x1024' })"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': settings.imageGenSize === '1024x1024' }">1:1 方图</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': settings.imageGenSize === '1536x1024' }" @click="patch({ imageGenSize: '1536x1024' })"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': settings.imageGenSize === '1536x1024' }">3:2 横图</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': settings.imageGenSize === '1024x1536' }" @click="patch({ imageGenSize: '1024x1536' })"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': settings.imageGenSize === '1024x1536' }">2:3 竖图</text></div>
        </div>
        <text class="secLbl" :style="tSub">生成前确认</text>
        <div class="chipRow">
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': settings.imageGenConfirm === 'ask' }" @click="patch({ imageGenConfirm: 'ask' })"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': settings.imageGenConfirm === 'ask' }">每次询问(ask)</text></div>
          <div class="rkChip" :style="tCard" :class="{ 'rkChipOn': settings.imageGenConfirm === 'auto' }" @click="patch({ imageGenConfirm: 'auto' })"><text class="rkChipText" :style="tText" :class="{ 'rkChipTextOn': settings.imageGenConfirm === 'auto' }">自动确认(auto)</text></div>
        </div>
        <text class="itemSub" :style="tSub">在聊天中让模型“画一张…”即可调用，或点下方测试生成：</text>
        <div class="btnRow"><div class="rkBtn rkBtnPrimary" @click="testImageGen"><text class="rkBtnText rkBtnTextLight">测试生成一张图片</text></div></div>
        <image v-if="genResultImg" :src="genResultImg" style="width: 320px; height: 180px; margin-top: 8px;" resize="contain" />
      </div>
    </scroller>

    <!-- 网页来源列表 -->
    <scroller v-else-if="kind === 'webSources'" class="listArea" scrollDirection="vertical">
      <div v-for="(s, i) in sourcesList" :key="i" class="card" :style="{ backgroundColor: t.surface, borderColor: t.border }" @click="openSource(s)">
        <text class="itemTitle" :style="tText">{{ s.title || s.url }}</text>
        <text class="itemSub" :style="tSub">{{ s.url }}</text>
      </div>
      <text v-if="!sourcesList.length" class="emptyTxt" :style="{ color: t.sub }">本条回复没有来源链接</text>
    </scroller>

    <!-- 网页来源阅读（不执行 JS） -->
    <scroller v-else-if="kind === 'webSource'" class="listArea" scrollDirection="vertical">
      <div class="formCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="itemTitle" :style="tText">{{ currentSource.title }}</text>
        <text class="itemSub" :style="tSub">{{ currentSource.url }}</text>
        <div class="btnRow"><div class="rkBtn" :style="tCard" @click="loadSourcePage"><text class="rkBtnText" :style="tText">重新获取正文</text></div></div>
        <text class="bodyTxt" :style="{ color: t.ink }" style="margin-top: 8px;">{{ pageBody || '加载中…' }}</text>
      </div>
    </scroller>

    <!-- 会话信息 -->
    <scroller v-else-if="kind === 'sessionInfo'" class="listArea" scrollDirection="vertical">
      <div class="formCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="itemTitle" :style="tText">会话统计</text>
        <text class="itemSub" :style="tSub">消息数：{{ infoMsgCount }} 条 · 本地估算输入 tokens：约 {{ infoTokens }}</text>
        <text class="itemSub" :style="tSub">模型最大上下文预算：{{ infoBudget }} · 预计占用 {{ infoPercent }}%</text>
        <div class="rkProgress" :style="{ backgroundColor: t.card }"><div class="rkProgressFill" :style="{ width: infoPercent + '%', backgroundColor: t.accent }"></div></div>
        <text class="itemTitle" :style="{ color: t.ink }" style="margin-top: 10px;">最近一次回复用量</text>
        <text class="itemSub" :style="tSub">{{ usageText }}</text>
      </div>
    </scroller>

    <!-- 上下文摘要 -->
    <scroller v-else-if="kind === 'contextSummary'" class="listArea" scrollDirection="vertical">
      <div class="formCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="itemTitle" :style="tText">当前上下文压缩摘要</text>
        <text class="itemSub" :style="tSub">{{ compInfo }}</text>
        <text class="bodyTxt" :style="{ color: t.ink }" style="margin-top: 8px;">{{ compSummary || '尚未进行过上下文压缩。' }}</text>
      </div>
    </scroller>

    <!-- 全屏函数图 -->
    <scroller v-else-if="kind === 'plot'" class="listArea" scrollDirection="vertical">
      <PlotCard v-if="plotData" :plot="plotData" :width="900" :height="190" />
      <div class="btnRow formPad">
        <div class="rkBtn" :style="tCard" @click="scalePlot(0.5)"><text class="rkBtnText" :style="tText">范围缩小(-5)</text></div>
        <div class="rkBtn" :style="tCard" @click="scalePlot(2)"><text class="rkBtnText" :style="tText">范围放大(+5)</text></div>
      </div>
    </scroller>

    <!-- 图片查看器 -->
    <div v-else-if="kind === 'imageViewer'" class="viewerBox" @click="zoom = !zoom">
      <image v-if="imageSrc" :src="imageSrc" :style="{ width: '900px', height: zoom ? '130px' : '190px' }" resize="contain" />
      <text class="viewerHint" :style="tSub">点击切换放大 / 缩小</text>
    </div>

    <!-- 相册与拍照入口 -->
    <scroller v-else-if="kind === 'album'" class="listArea" scrollDirection="vertical">
      <div class="formCard" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="itemTitle" :style="tText">相册</text>
        <text class="itemSub" :style="tSub">选择系统文件选择器中的图片（PNG/JPG），加入待发送草稿。</text>
        <div class="btnRow"><div class="rkBtn rkBtnPrimary" @click="emit('pickImage')"><text class="rkBtnText rkBtnTextLight">打开相册选择图片</text></div></div>
      </div>
    </scroller>
  </div>
</template>

<script lang="ts">
import { toast, pickFile, openIme, httpGet } from "@openfalcon/sdk";
import { themeMixin } from "../lib/theme";
import PlotCard from "../components/PlotCard.vue";
import { loadPresets, savePreset, deletePreset, getDb, loadMessages, saveSession, deleteSessionRow, addMemory, removeMemory, loadMemories } from "../lib/db";
import { uid, estimateTokens } from "../lib/service";
import { generateImage } from "../lib/api";
import type { Preset, Settings, ChatSession } from "../lib/types";
import RkTextField from "../components/RkTextField.vue";

export default {
  name: "SubPages",
  components: {PlotCard, RkTextField},
  mixins: [themeMixin],
  props: {
    kind: { type: String, required: true },
    arg: { type: Object, default: null },
    settings: { type: Object, required: true },
    providers: { type: Array, default: () => [] },
    presets: { type: Array, default: () => [] },
    activePresetId: { type: String, default: "default" },
    session: { type: Object, default: null },
    messages: { type: Array, default: () => [] },
  },
  data() {
    return {
      editMode: false, editingId: "",
      pf: { name: "", promptMode: "inherit", prompt: "", modelId: "", modelWhen: "empty", effort: "", compressionModelId: "" } as any,
      archived: [] as ChatSession[],
      memInput: "", memories: loadMemories(),
      genResultImg: "",
      pageBody: "", currentSource: { title: "", url: "" } as any,
      zoom: false,
    };
  },
  computed: {
    dark(): boolean { return (this.settings as any)?.theme === "dark"; },
    title(): string {
      const map: Record<string, string> = {
        presets: "会话预设", archives: "归档会话", archiveChat: "只读会话查看", memory: "跨会话记忆",
        imageGen: "文生图", webSources: "参考来源", webSource: "网页阅读", sessionInfo: "会话信息",
        contextSummary: "上下文摘要", plot: "函数图查看器", imageViewer: "图片查看", album: "相册",
      };
      return map[this.kind] || "详情";
    },
    simpleMsgs(): any[] {
      if (this.kind === "archiveChat" && this.arg) return getDb().all("SELECT * FROM messages WHERE session_id=? ORDER BY seq", [this.arg.id]).map((r: any) => ({ id: r.id, role: r.role, text: r.output_text })) as any[];
      return [];
    },
    sourcesList(): any[] { return (this.arg as any)?.sources || []; },
    infoMsgCount(): number { return (this.messages as any[]).length; },
    infoTokens(): number { return estimateTokens((this.messages as any[]).map((m) => m.text + (m.reasoning || "")).join("\n")); },
    infoBudget(): number { return (this.session as any)?.meta?.contextBudget || 16384; },
    infoPercent(): number { return Math.min(100, Math.round(this.infoTokens / this.infoBudget * 100)); },
    usageText(): string {
      const last = [...(this.messages as any[])].reverse().find((m) => m.meta?.usage);
      if (!last) return "本次会话尚未记录接口 usage";
      const u = last.meta.usage;
      return `输入 ${u.input || u.prompt_tokens || 0} · 输出 ${u.output || u.completion_tokens || 0} tokens`;
    },
    compSummary(): string { return (this.session as any)?.meta?.compression?.summary || ""; },
    compInfo(): string {
      const c = (this.session as any)?.meta?.compression;
      return c ? `已摘要前 ${c.coveredCount} 条消息，其后原文完整保留` : "";
    },
    plotData(): any { return this.arg?.plot || this.arg || null; },
    imageSrc(): string { return this.arg?.src || this.arg || ""; },
  },
  mounted() { if (this.kind === "archives") this.loadArchives(); },
  watch: {
    kind() { if (this.kind === "archives") this.loadArchives(); if (this.kind === "memory") this.memories = loadMemories(); },
  },
  methods: {
    emit(n: string, p?: any) { this.$emit(n, p); },
    patch(obj: any) { this.emit("updateSettings", obj); },
    editPreset(p: Preset) {
      this.editMode = true; this.editingId = p.id;
      this.pf = { name: p.name, promptMode: p.promptMode, prompt: p.prompt, modelId: p.modelId, modelWhen: p.modelWhen, effort: p.effort, compressionModelId: p.compressionModelId };
    },
    newPreset() {
      this.editMode = true; this.editingId = uid("preset");
      this.pf = { name: "新预设", promptMode: "custom", prompt: "", modelId: "", modelWhen: "empty", effort: "", compressionModelId: "" };
    },
    usePreset(id: string) { this.emit("usePreset", id); toast("已切换会话预设"); },
    saveCurrentPreset() {
      if (!this.pf.name.trim()) { toast("预设名称不能为空"); return; }
      savePreset({ id: this.editingId, ...this.pf } as Preset);
      this.editMode = false;
      this.emit("reloadPresets");
      toast("预设已保存");
    },
    delPreset(id: string) { deletePreset(id); this.editMode = false; this.emit("reloadPresets"); },
    loadArchives() {
      this.archived = getDb().all("SELECT * FROM sessions WHERE status='archived' ORDER BY updated_at DESC").map((r: any) => ({
        id: r.id, title: r.title, status: r.status, createdAt: r.created_at, updatedAt: r.updated_at, lastMessageAt: r.last_message_at,
        defaultProviderId: r.default_provider_id, defaultModelId: r.default_model_id, messageCount: r.message_count, previewText: r.preview_text, pinnedAt: r.pinned_at, meta: {},
      })) as ChatSession[];
    },
    viewArchive(s: ChatSession) { this.emit("viewArchive", s); },
    restoreArchive(s: ChatSession) { saveSession({ ...s, status: "active" }); this.loadArchives(); toast("已还原到历史"); },
    delArchive(id: string) { deleteSessionRow(id); this.loadArchives(); },
    addMem() {
      if (!this.memInput.trim()) return;
      addMemory(this.memInput.trim());
      this.memInput = ""; this.memories = loadMemories();
      toast("记忆已添加");
    },
    removeMem(id: string) { removeMemory(id); this.memories = loadMemories(); },
    async testImageGen() {
      const s = this.settings as Settings;
      const prov = (this.providers as any[]).find((p) => p.id === s.imageGenProvider) || (this.providers as any[])[0];
      if (!prov) { toast("请先添加渠道"); return; }
      try {
        const res = await openIme({ text: "一只可爱的猫咪在阳光下读书", placeholder: "绘图提示词" } as any);
        if (!res || !res.confirmed || !res.text.trim()) return;
        toast("正在生成图片…");
        const url = s.imageGenUrl || prov.baseUrl;
        this.genResultImg = await generateImage(url, s.imageGenApiKey || prov.apiKey, s.imageGenModel || "dall-e-3", res.text.trim(), s.imageGenSize);
        toast("生成成功");
      } catch (e: any) { toast("生图失败：" + (e?.message || e)); }
    },
    openSource(s: any) { this.currentSource = s; this.pageBody = ""; this.emit("openSource", s); },
    async loadSourcePage() {
      const u = this.currentSource?.url;
      if (!u) return;
      this.pageBody = "加载中…";
      try {
        const r: any = await httpGet(u, { timeout: 15000 });
        let html = typeof r.data === "string" ? r.data : JSON.stringify(r.data);
        html = html.replace(/<script[\s\S]*?<\/script>/gi, "").replace(/<style[\s\S]*?<\/style>/gi, "").replace(/<[^>]+>/g, "\n");
        html = html.replace(/\n{3,}/g, "\n\n").trim();
        this.pageBody = html.slice(0, 16000);
      } catch (e: any) { this.pageBody = "读取失败：" + (e?.message || e); }
    },
    scalePlot(factor: number) {
      if (!this.plotData) return;
      const cx = ((this.plotData.xmin || -10) + (this.plotData.xmax || 10)) / 2;
      const half = ((this.plotData.xmax || 10) - (this.plotData.xmin || -10)) / 2 * factor;
      const p = { ...this.plotData, xmin: cx - half, xmax: cx + half };
      this.emit("scalePlot", p);
    },
  },
};
</script>

<style>
.pageRoot { display: flex; flex-direction: column; width: 960px; height: 266px; background-color: #F7F3EB; }
.pageHeader { flex-direction: row; align-items: center; height: 48px; padding: 0 10px; border-bottom-width: 1px; border-bottom-color: #E9E4DA; }
.backBtn { width: 44px; height: 44px; border-radius: 22px; background-color: #EFEAE0; align-items: center; justify-content: center; margin-right: 8px; }
.backTxt { font-size: 26px; color: #201B16; margin-top: -2px; }
.pageTitle { font-size: 16px; font-weight: 700; color: #201B16; }
.listArea { flex: 1; height: 222px; padding: 4px 10px; }
.card { background-color: #FFFDF9; border-radius: 10px; padding: 8px 10px; margin-bottom: 6px; border-width: 1px; border-color: #E9E4DA; }
.rowBetween { flex-direction: row; justify-content: space-between; align-items: center; }
.itemTitle { font-size: 14px; font-weight: 700; color: #201B16; }
.itemSub { font-size: 13px; color: #7A7267; margin-top: 3px; }
.link { font-size: 13px; color: #5B57D6; padding: 2px 8px; }
.miniLink { font-size: 13px; color: #5B57D6; padding: 2px 6px; }
.miniDel { font-size: 13px; color: #B3261E; padding: 2px 8px; }
.btnRow { flex-direction: row; align-items: center; margin-top: 6px; gap: 8px; }
.formPad { padding: 6px 4px; }
.formCard { background-color: #FFFDF9; border-radius: 12px; padding: 10px; margin-bottom: 8px; }
.secLbl { font-size: 13px; color: #7A7267; margin-top: 4px; margin-bottom: 3px; }
.chipRow { flex-direction: row; flex-wrap: wrap; margin-bottom: 4px; }
.emptyTxt { font-size: 13px; color: #7A7267; text-align: center; padding: 20px; }
.msgCard { background-color: #FFFDF9; border-radius: 10px; padding: 8px; margin-bottom: 6px; }
.roleSmall { font-size: 13px; color: #3B38A5; }
.bodyTxt { font-size: 13px; color: #4A443B; line-height: 19px; }
.viewerBox { flex: 1; align-items: center; justify-content: center; height: 222px; }
.viewerHint { font-size: 13px; color: #4A443B; margin-top: 4px; }
</style>
