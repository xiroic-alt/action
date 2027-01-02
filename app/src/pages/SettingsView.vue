<template>
  <div class="pageRoot" :style="tBg">
    <div class="pageHeader" :style="{ backgroundColor: t.bg, borderColor: t.border }">
      <div class="backBtn" :style="tCard" @click="emit('back')"><text class="backTxt" :style="tText">‹</text></div>
      <text class="pageTitle" :style="tText">{{ headerTitle }}</text>
      <text v-if="sub !== 'home'" class="subClose" :style="tAccent" @click="sub = 'home'">返回上级</text>
    </div>

    <!-- 设置主分组页（对齐原应用顺序） -->
    <scroller v-if="sub === 'home'" class="listArea" scrollDirection="vertical">
      <div v-for="g in groups" :key="g.key" class="groupBox" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <div class="groupHead" :style="tCard" @click="toggleGroup(g.key)">
          <text class="groupTitle" :style="tAccent">{{ g.title }}</text>
          <text class="groupArrow" :style="tSub">{{ openGroups[g.key] ? '▼' : '›' }}</text>
        </div>
        <div v-if="openGroups[g.key]" class="groupBody">
          <div v-for="row in g.rows" :key="row.key" class="settingRow" :style="{ borderColor: t.border }" @click="onRowClick(row)">
            <div class="rowTextBox">
              <text class="rowTitle" :style="tText">{{ row.label }}</text>
              <text v-if="row.desc" class="rowDesc" :style="tSub">{{ row.desc }}</text>
            </div>
            <text class="rowValue" :class="row.action ? 'linkColor' : ''" :style="tSub">{{ row.value || (row.action ? '›' : '') }}</text>
          </div>
        </div>
      </div>
    </scroller>

    <!-- 字体大小预览页（对齐原应用 75-150%） -->
    <scroller v-else-if="sub === 'font'" class="listArea" scrollDirection="vertical">
      <div class="cardBox" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="tipText" :style="tSub">预览效果（未保存前不影响其他页面）</text>
        <text :style="{ fontSize: previewFont(22) + 'px', color: t.ink, fontWeight: 700, marginTop: '8px' }">标题示例：一元二次方程</text>
        <text :style="{ fontSize: previewFont(15) + 'px', color: t.ink, marginTop: '6px' }">正文示例：x = (-b ± √(b² - 4ac)) / 2a。调整字体后所有气泡、菜单、代码块同步缩放。</text>
        <text class="bigVal" :style="{ fontSize: previewFont(18) + 'px', color: t.accent, marginTop: '10px' }">当前预览：{{ fontDraft }}%</text>
        <div class="chipRow">
          <div class="rkChip" v-for="v in [75, 85, 95, 100, 110, 125, 150]" :key="v" :style="fontDraft === v ? primary : tCard" @click="fontDraft = v"><text class="rkChipText" :style="fontDraft === v ? { color: t.onAccent } : tText">{{ v + '%' }}</text></div>
        </div>
        <div class="btnRow">
          <div class="rkBtn" :style="tCard" @click="fontDraft = 100"><text class="rkBtnText" :style="tText">恢复默认</text></div>
          <div class="rkBtn" :style="primary" @click="saveFont"><text class="rkBtnText" :style="{ color: t.onAccent }">保存</text></div>
        </div>
      </div>
    </scroller>

    <!-- 余额面板 -->
    <scroller v-else-if="sub === 'balance'" class="listArea" scrollDirection="vertical">
      <div class="cardBox" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <div class="rowBetween">
          <text class="rowTitle" :style="tText">账户余额</text>
          <div class="rkBtn" :style="tCard" @click="refreshBalances"><text class="rkBtnText" :style="tText">{{ balanceLoading ? '刷新中…' : '刷新' }}</text></div>
        </div>
        <text class="tipText" :style="tSub">查询所有配置了“余额查询厂商”的渠道（不查询的渠道自动跳过）。</text>
        <div v-for="(b, i) in balances" :key="i" class="balItem" :style="{ backgroundColor: t.card }">
          <text class="provName" :style="tText">{{ b.name }}（{{ b.vendor }}）</text>
          <text v-if="b.error" class="errTxt" :style="{ color: t.danger }">查询失败：{{ b.error }}<template v-if="b.items.length"> · 上次结果：{{ b.items[0] }}</template></text>
          <text v-for="(it, j) in b.items" :key="j" class="balText" :style="{ color: t.ok }">{{ it }}</text>
        </div>
      </div>
    </scroller>

    <!-- 关于页 -->
    <scroller v-else-if="sub === 'about'" class="listArea" scrollDirection="vertical">
      <div class="cardBox" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="bigTitle" :style="{ color: t.ink }">PenChat (OpenFalcon)</text>
        <text class="provSub" :style="{ color: t.ink }">版本 0.2.0 · OpenFalcon QuickJS 运行时 · 对标 PenChat 0.4.1</text>
        <text class="provSub" :style="{ color: t.ink }">原项目作者：ls-jl · 上游仓库：github.com/ls-jl/PenChat</text>
        <text class="provSub" :style="{ color: t.ink }">本移植基于 OpenFalcon SDK（MIT License）编写，保留与上游一致的核心交互、模型配置与提示词预设。</text>
        <div class="btnRow">
          <div class="rkBtn" :style="tCard" @click="emit('onboarding')"><text class="rkBtnText" :style="tText">重看 7 页使用引导</text></div>
        </div>
      </div>
    </scroller>

    <!-- 导入与导出子页 -->
    <scroller v-else class="listArea" scrollDirection="vertical">
      <div class="cardBox" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="rowTitle" :style="tText">导出聊天</text>
        <text class="tipText" :style="tSub">将最近 20 个会话导出为 Markdown 文件到公共目录 /userdisk/Favorite/PenChat/导出/聊天/（不含 API Key）。</text>
        <div class="btnRow">
          <div class="rkBtn rkBtnPrimary" @click="doExportChats"><text class="rkBtnText rkBtnTextLight">导出全部会话(.md)</text></div>
          <div class="rkBtn" :style="tCard" @click="doExportPresets"><text class="rkBtnText" :style="tText">导出预设(.json)</text></div>
        </div>
      </div>
      <div class="cardBox" :style="{ backgroundColor: t.surface, borderColor: t.border }">
        <text class="rowTitle" :style="tText">导入聊天 / 预设</text>
        <text class="tipText" :style="tSub">支持从系统文件选择器选择 .md / .txt 导入为会话，或导入 .penchat-presets.json 预设文件。</text>
        <div class="btnRow">
          <div class="rkBtn" :style="tCard" @click="doImportChat"><text class="rkBtnText" :style="tText">导入聊天(.md/.txt)</text></div>
          <div class="rkBtn" :style="tCard" @click="doImportPresets"><text class="rkBtnText" :style="tText">导入预设(.json)</text></div>
        </div>
        <text class="tipText" :style="tSub">持久化导出目录：{{ settings.persistentExportDir ? '开启（保留导出文件）' : '关闭（普通导出仍保留，便于分享）' }}</text>
      </div>
    </scroller>
  </div>
</template>

<script lang="ts">
import { toast, openIme, pickFile, setKeepScreenOn } from "@openfalcon/sdk";
import { themeMixin } from "../lib/theme";
import { httpGet, getGripHand, setGripHand, getRuntimeInfo } from "@openfalcon/sdk";
import type { Settings, ChatSession, Provider } from "../lib/types";
import { loadPresets, savePreset, getDb, saveSession, loadMessages } from "../lib/db";
import { queryBalance } from "../lib/api";
import { uid, exportSessionMarkdown } from "../lib/service";

export default {
  name: "SettingsView",
  components: {},
  mixins: [themeMixin],
  props: {
    settings: { type: Object, required: true },
    initialSub: { type: String, default: "" },
    providers: { type: Array, default: () => [] },
    sessions: { type: Array, default: () => [] },
  },
  data() {
    return {
      sub: (this.initialSub as string) || "home",
      openGroups: { model: true, tools: true, chat: true, app: false } as Record<string, boolean>,
      fontDraft: (this.settings as any).fontPercent || 100,
      balanceLoading: false,
      balances: [] as any[],
    };
  },
  computed: {
    dark(): boolean { return (this.settings as any)?.theme === "dark"; },

    headerTitle(): string {
      if (this.sub === "font") return "字体大小";
      if (this.sub === "balance") return "账户余额";
      if (this.sub === "about") return "关于 PenChat";
      if (this.sub === "transfer") return "导入与导出";
      return "设置";
    },
    groups(): any[] {
      const s = this.settings as Settings;
      const effLabel: Record<string, string> = { collapsed: "折叠(默认收起)", during: "思考时显示", always: "始终显示" };
      const editLabel: Record<string, string> = { ask: "每次询问", archive: "自动建副本", overwrite: "直接覆盖" };
      return [
        {
          key: "model", title: "模型",
          rows: [
            { key: "gotoModels", label: "模型管理", desc: "渠道、模型列表、思考档位与能力库", value: "", action: true },
          ],
        },
        {
          key: "tools", title: "工具调用",
          rows: [
            { key: "newChatWeb", label: "新聊天联网搜索", desc: "开启 / 关闭 / 使用最近一次", value: s.newChatWeb === "on" ? "开启" : s.newChatWeb === "off" ? "关闭" : "使用最近一次" },
            { key: "plotEnabled", label: "本地函数绘图", desc: "模型可通过工具请求绘制数学函数曲线", value: s.plotEnabled ? "已开启" : "已关闭" },
            { key: "memoryEnabled", label: "跨会话记忆", desc: "管理记忆条目与隐私开关", value: s.memoryEnabled ? "已开启 · 管理 ›" : "已关闭 · 管理 ›" },
            { key: "imageGen", label: "文生图", desc: "服务商、模型、画幅与生成前确认", value: s.imageGenModel ? s.imageGenModel : "未配置 ›", action: true },
          ],
        },
        {
          key: "chat", title: "聊天",
          rows: [
            { key: "presetEnabled", label: "会话预设入口", desc: "在聊天页显示预设切换（预设内容在聊天加号菜单编辑）", value: s.presetEnabled ? "显示" : "隐藏" },
            { key: "presetsManage", label: "管理会话预设", desc: "新建、编辑提示词、绑定模型与思考强度", value: "›", action: true },
            { key: "reasoningDisplay", label: "思考过程", desc: "折叠 / 思考时显示 / 始终显示", value: effLabel[s.reasoningDisplay] || s.reasoningDisplay },
            { key: "autoTitle", label: "自动命名", desc: "首条回复完成后自动生成会话标题", value: s.autoTitle ? "开启" : "关闭" },
            { key: "autoCompress", label: "自动上下文压缩", desc: `达到最大上下文阈值时自动交接摘要（当前 ${s.compressPercent}%）`, value: s.autoCompress ? "开启" : "关闭" },
            { key: "compressPercent", label: "自动压缩阈值", desc: "10%～95%，默认 75%", value: s.compressPercent + "%" },
            { key: "autoSendImage", label: "图片自动发送", desc: "扫描/选图加入待发区后是否立即发送", value: s.autoSendImage ? "开启" : "关闭" },
            { key: "historyTimeDisplay", label: "历史时间显示", desc: "历史列表时间格式", value: s.historyTimeDisplay === "time" ? "日期时间" : s.historyTimeDisplay === "title" ? "仅日期" : "隐藏" },
            { key: "editMode", label: "编辑消息默认方式", desc: "编辑已发送消息时的处理策略", value: editLabel[s.editMode] || s.editMode },
            { key: "retryArchivePrompt", label: "重试前提示归档", desc: "重试较早回复前询问是否保留副本", value: s.retryArchivePrompt ? "开启" : "关闭" },
            { key: "archives", label: "归档会话", desc: "查看、还原或删除已归档会话", value: "›", action: true },
            { key: "pullSensitivity", label: "上滑新建灵敏度", desc: `当前偏移 ${s.pullSensitivity}%（-25%～+25%）`, value: s.pullSensitivity + "%" },
          ],
        },
        {
          key: "app", title: "应用",
          rows: [
            { key: "theme", label: "主题", desc: "深色纯黑（#000/#FFFDF9/#5B57D6） / 浅色", value: s.theme === "dark" ? "深色" : "浅色" },
            { key: "font", label: "字体大小", desc: "75%～150%，全局文字缩放", value: s.fontPercent + "% ›", action: true },
            { key: "uiScale", label: "界面缩放", desc: "按钮与间距缩放 75%～150%（当前保留 px 稳定）", value: s.uiScalePercent + "%" },
            { key: "refreshHz", label: "界面刷新率", desc: "30Hz / 60Hz", value: s.refreshHz + "Hz" },
            { key: "gripHand", label: "左右手模式", desc: "翻转 180° 屏幕与触控（OpenFalcon 硬件层）", value: s.gripLeft ? "左手" : "右手" },
            { key: "transfer", label: "导入与导出", desc: "导出 Markdown / 预设 JSON，导入聊天或预设", value: "›", action: true },
            { key: "persistentExportDir", label: "持久化导出目录", desc: "关闭时退出清理临时导出文件", value: s.persistentExportDir ? "开启" : "关闭" },
            { key: "httpIdleSeconds", label: "连接保留时间", desc: "HTTP 空闲连接保留秒数 15～600", value: s.httpIdleSeconds + "s" },
            { key: "balance", label: "查询账户余额", desc: "DeepSeek / Kimi / 硅基流动 / 302.AI", value: "›", action: true },
            { key: "about", label: "关于 PenChat", desc: "版本信息、项目地址与使用引导", value: "›", action: true },
          ],
        },
      ];
    },
  },
  methods: {
    emit(n: string, p?: any) { this.$emit(n, p); },
    update(patch: Partial<Settings>) {
      this.emit("updateSettings", patch);
    },
    previewFont(base: number): number { return Math.round(base * this.fontDraft / 100); },
    saveFont() {
      this.update({ fontPercent: this.fontDraft });
      this.sub = "home";
      toast("字体大小已保存为 " + this.fontDraft + "%");
    },
    toggleGroup(k: string) { this.openGroups = { ...this.openGroups, [k]: !this.openGroups[k] }; },
    cycleList(key: string, list: any[], field: string, labelMap?: Record<string, string>) {
      const cur = (this.settings as any)[key];
      const idx = list.indexOf(cur);
      const next = list[(idx + 1) % list.length];
      this.update({ [field]: next });
      void labelMap;
    },
    onRowClick(row: any) {
      const s = this.settings as Settings;
      switch (row.key) {
        case "gotoModels": this.emit("gotoModels"); break;
        case "newChatWeb": {
          const opts = ["on", "off", "recent"];
          const next = opts[(opts.indexOf(s.newChatWeb) + 1) % opts.length];
          this.update({ newChatWeb: next }); toast("新聊天联网搜索：" + (next === "on" ? "开启" : next === "off" ? "关闭" : "使用最近一次"));
          break;
        }
        case "plotEnabled": this.update({ plotEnabled: !s.plotEnabled }); break;
        case "memoryEnabled": this.emit("memory"); break;
        case "imageGen": this.emit("imageGen"); break;
        case "presetEnabled": this.update({ presetEnabled: !s.presetEnabled }); break;
        case "presetsManage": this.emit("presets"); break;
        case "reasoningDisplay": {
          const opts = ["collapsed", "during", "always"];
          const next = opts[(opts.indexOf(s.reasoningDisplay) + 1) % opts.length];
          this.update({ reasoningDisplay: next as any }); toast("思考过程显示：" + next);
          break;
        }
        case "autoTitle": this.update({ autoTitle: !s.autoTitle }); break;
        case "autoCompress": this.update({ autoCompress: !s.autoCompress }); break;
        case "compressPercent": {
          const next = s.compressPercent >= 95 ? 10 : s.compressPercent + 5;
          this.update({ compressPercent: next }); toast("自动压缩阈值：" + next + "%");
          break;
        }
        case "autoSendImage": this.update({ autoSendImage: !s.autoSendImage }); break;
        case "historyTimeDisplay": {
          const opts = ["time", "title", "off"];
          const next = opts[(opts.indexOf(s.historyTimeDisplay) + 1) % opts.length];
          this.update({ historyTimeDisplay: next as any });
          break;
        }
        case "editMode": {
          const opts = ["ask", "archive", "overwrite"];
          const next = opts[(opts.indexOf(s.editMode) + 1) % opts.length];
          this.update({ editMode: next as any });
          break;
        }
        case "retryArchivePrompt": this.update({ retryArchivePrompt: !s.retryArchivePrompt }); break;
        case "archives": this.emit("archives"); break;
        case "pullSensitivity": {
          const next = s.pullSensitivity >= 25 ? -25 : s.pullSensitivity + 5;
          this.update({ pullSensitivity: next }); toast("上滑灵敏度：" + next + "%");
          break;
        }
        case "theme": this.update({ theme: s.theme === "dark" ? "light" : "dark" }); toast("主题已切换"); break;
        case "font": this.fontDraft = s.fontPercent; this.sub = "font"; break;
        case "uiScale": {
          const next = s.uiScalePercent >= 150 ? 75 : s.uiScalePercent + 5;
          this.update({ uiScalePercent: next }); toast("界面缩放（记录值）：" + next + "%");
          break;
        }
        case "refreshHz": this.update({ refreshHz: s.refreshHz === 60 ? 30 : 60 }); break;
        case "gripHand": {
          const next = !s.gripLeft;
          try { setGripHand(next ? "left" : "right"); } catch (e) { toast("当前设备不支持左右手切换"); }
          this.update({ gripLeft: next });
          break;
        }
        case "transfer": this.sub = "transfer"; break;
        case "persistentExportDir": this.update({ persistentExportDir: !s.persistentExportDir }); break;
        case "httpIdleSeconds": {
          const next = s.httpIdleSeconds >= 600 ? 30 : s.httpIdleSeconds + 15;
          this.update({ httpIdleSeconds: next });
          break;
        }
        case "balance": this.sub = "balance"; this.refreshBalances(); break;
        case "about": this.sub = "about"; break;
      }
    },
    async refreshBalances() {
      const list = (this.providers as Provider[]).filter((p) => p.meta?.balanceVendor);
      if (!list.length) { toast("请先在模型管理中为渠道选择“余额查询厂商”"); this.balances = []; return; }
      this.balanceLoading = true;
      const out = [];
      for (const p of list.slice(0, 6)) {
        try {
          const b = await queryBalance(p);
          out.push({ name: p.name, vendor: b.vendor, items: b.items, error: b.error, time: b.time });
        } catch (e: any) {
          out.push({ name: p.name, vendor: p.meta?.balanceVendor, items: [], error: e?.message || "失败" });
        }
      }
      this.balances = out;
      this.balanceLoading = false;
    },
    doExportChats() {
      try {
        const req = (globalThis as any).require;
        const fs = req("fs");
        const base = "/userdisk/Favorite/PenChat/导出/聊天";
        fs.mkdirSync(base, { recursive: true });
        const list = (this.sessions as ChatSession[]).slice(0, 20);
        let count = 0;
        for (const s of list) {
          const md = exportSessionMarkdown(s, loadMessages(s.id));
          const safeName = s.title.replace(/[\\/:*?"<>|\s]+/g, "_").slice(0, 30) || s.id;
          fs.writeFileSync(`${base}/${safeName}-${s.id.slice(-5)}.md`, md);
          count++;
        }
        toast("已导出 " + count + " 个会话到 /userdisk/Favorite/PenChat/导出/聊天/");
      } catch (e: any) {
        toast("导出失败：" + (e?.message || e));
      }
    },
    doExportPresets() {
      try {
        const fs = (globalThis as any).require("fs");
        const base = "/userdisk/Favorite/PenChat/导出/预设";
        fs.mkdirSync(base, { recursive: true });
        const presets = loadPresets().map((p) => ({ name: p.name, prompt_mode: p.promptMode, prompt: p.prompt, model_id: p.modelId, effort: p.effort }));
        const path = `${base}/penchat-presets-${Date.now()}.json`;
        fs.writeFileSync(path, JSON.stringify({ format: "penchat", version: 1, kind: "presets", presets }, null, 2));
        toast("预设已导出到：" + path);
      } catch (e: any) { toast("导出失败：" + (e?.message || e)); }
    },
    async doImportChat() {
      try {
        const res = await pickFile({ mimeType: "text/*", extensions: [".md", ".txt"], title: "选择聊天文件" } as any);
        if (!res || res.canceled || !res.uri) return;
        const fs = (globalThis as any).require("fs");
        const path = String(res.uri).replace(/^file:\/\//, "").replace(/^grant:\/\//, "");
        let content = "";
        try { content = fs.readFileSync(path, "utf8"); } catch {
          // 兼容 grant:// 虚拟 URI（原生 fs 模块可读）
          const { readTextSync } = await import("@openfalcon/sdk");
          content = readTextSync(res.uri);
        }
        if (!content.trim()) { toast("文件内容为空"); return; }
        const sid = uid("sess");
        const now = Date.now();
        const title = content.split("\n")[0].replace(/^#\s*/, "").slice(0, 30) || "导入的聊天";
        saveSession({ id: sid, title, status: "active", createdAt: now, updatedAt: now, lastMessageAt: now, defaultProviderId: "", defaultModelId: "", messageCount: 1, previewText: content.slice(0, 80), pinnedAt: 0, meta: {} });
        getDb().run("INSERT INTO messages(id,session_id,seq,role,status,created_at,provider_id,model_id,output_text,reasoning_text,metadata_json,parent_id,active_branch) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,1)",
          [uid("m"), sid, 1, "assistant", "ok", now, "", "", content, "", "{}", ""]);
        toast("已导入为会话：" + title);
      } catch (e: any) { toast("导入失败：" + (e?.message || String(e))); }
    },
    async doImportPresets() {
      try {
        const res = await pickFile({ mimeType: "application/json", extensions: [".json"], title: "选择预设 JSON" } as any);
        if (!res || res.canceled || !res.uri) return;
        const { readTextSync } = await import("@openfalcon/sdk");
        const j = JSON.parse(readTextSync(res.uri));
        const list = Array.isArray(j) ? j : (j.presets || []);
        let n = 0;
        for (const it of list) {
          if (!it || !it.name) continue;
          savePreset({
            id: uid("preset"), name: String(it.name).slice(0, 32),
            promptMode: (it.prompt_mode === "clear" ? "clear" : it.prompt ? "custom" : "inherit") as any,
            prompt: String(it.prompt || ""), modelId: String(it.model_id || ""), modelWhen: "empty",
            effort: String(it.effort || ""), effortWhen: "empty", compressionModelId: "",
          });
          n++;
        }
        toast("已导入 " + n + " 个预设");
      } catch (e: any) { toast("预设导入失败：" + (e?.message || e)); }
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
.subClose { font-size: 14px; color: #5B57D6; padding: 10px 14px; }
.listArea { flex: 1; height: 222px; padding: 4px 10px; }
.groupBox { background-color: #FFFDF9; border-radius: 12px; margin-bottom: 8px; border-width: 1px; border-color: #E9E4DA; }
.groupHead { flex-direction: row; justify-content: space-between; align-items: center; padding: 12px 12px; background-color: #EFEAE0; border-top-left-radius: 12px; border-top-right-radius: 12px; }
.groupTitle { font-size: 14px; font-weight: 700; color: #3B38A5; }
.groupArrow { font-size: 13px; color: #7A7267; }
.groupBody { padding: 2px 8px; }
.settingRow { flex-direction: row; align-items: center; justify-content: space-between; padding: 10px 8px; min-height: 48px; border-bottom-width: 1px; border-bottom-color: #E9E4DA; }
.rowTextBox { flex: 1; padding-right: 8px; }
.rowTitle { font-size: 13px; font-weight: 700; color: #201B16; }
.rowDesc { font-size: 13px; color: #4A443B; margin-top: 1px; }
.rowValue { font-size: 13px; color: #7A7267; }
.linkColor { color: #5B57D6; }
.cardBox { background-color: #FFFDF9; border-radius: 12px; padding: 10px; margin-bottom: 8px; }
.rowBetween { flex-direction: row; justify-content: space-between; align-items: center; }
.tipText { font-size: 13px; color: #7A7267; margin-top: 6px; line-height: 16px; }
.chipRow { flex-direction: row; flex-wrap: wrap; margin-top: 8px; }
.btnRow { flex-direction: row; align-items: center; margin-top: 10px; gap: 8px; }
.bigVal { margin-top: 8px; }
.balItem { background-color: #F2EDE3; border-radius: 8px; padding: 6px; margin-top: 6px; }
.provName { font-size: 13px; font-weight: 700; color: #201B16; }
.provSub { font-size: 13px; color: #4A443B; margin-top: 4px; }
.balText { font-size: 13px; color: #2E7D32; margin-top: 3px; }
.errTxt { font-size: 13px; color: #B3261E; margin-top: 3px; }
.bigTitle { font-size: 20px; font-weight: 700; color: #201B16; }
</style>
