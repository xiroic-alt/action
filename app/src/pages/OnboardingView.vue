<template>
  <div class="obRoot" :style="tBg">
    <div class="obTop">
      <text class="obStep" :style="tAccent">{{ idx + 1 }} / 7</text>
      <text v-if="idx >= 3" class="obSkip" :style="tSub" @click="finish">跳过引导</text>
    </div>
    <div class="obCard" :style="{ backgroundColor: t.surface, borderColor: t.border, transform: 'translateX(' + slideX + 'px)' }">
      <text class="obTitle" :style="tText">{{ page.title }}</text>
      <text class="obDesc" :style="tSub">{{ page.desc }}</text>
      <div class="obDemo">
        <div class="obBubbleA" :style="{ backgroundColor: t.accent, color: t.onAccent }"><text class="obBubbleText" :style="{ color: t.onAccent }">{{ page.demoUser }}</text></div>
        <div class="obBubbleB" :style="tCard"><text class="obBubbleText" :style="tText">{{ page.demoAi }}</text></div>
      </div>
    </div>
    <div class="obBtns">
      <div class="rkBtn" :style="tCard" v-if="idx > 0" @click="go(idx - 1)"><text class="rkBtnText" :style="tText">上一页</text></div>
      <div class="rkBtn" :style="primary" v-if="idx < 6" @click="go(idx + 1)"><text class="rkBtnText" :style="{ color: t.onAccent }">{{ idx < 2 ? '下一页' : '下一步' }}</text></div>
      <div class="rkBtn" :style="primary" @click="finish"><text class="rkBtnText" :style="{ color: t.onAccent }">开始使用 PenChat</text></div>
    </div>
  </div>
</template>

<script lang="ts">
import { themeMixin } from "../lib/theme";

export default {
  name: "OnboardingView",
  components: {},
  mixins: [themeMixin],
  props: { theme: { type: String, default: "light" } },
  computed: {
    dark(): boolean { return this.theme === "dark"; },
    page(): any { return (this.pages as any[])[this.idx] || (this.pages as any[])[0]; },
  },
  data() {
    return {
      idx: 0, slideX: 0, animTimer: null as any,
      pages: [
        { title: "欢迎使用 PenChat", desc: "让词典笔可以扫描、拍照，与 AI 聊天。本应用运行在 OpenFalcon 上，界面与功能对齐 PenChat 0.4.1。", demoUser: "你好，PenChat！", demoAi: "你好！我们可以直接聊天、扫描拼接图片、绘图或联网查资料。" },
        { title: "左滑历史与新建", desc: "从屏幕左边缘向右滑（或点左上角 ≡）打开历史抽屉：支持置顶、重命名、归档、导出、删除与搜索。", demoUser: "帮我保留上次聊天记录", demoAi: "所有会话都保存在本地数据库，底部上拉还可以快速新建聊天。" },
        { title: "笔尖扫描：成图与文字", desc: "点击输入框下方「划扫成图」可驱动原生拼接引擎把整段纸面拼成高清图；「笔尖OCR」则直接识别文字。", demoUser: "[扫描拼接图]", demoAi: "我看到了这道几何题，下面给你完整解题步骤…" },
        { title: "模型、思考强度与预设", desc: "点顶部模型名切换模型、强度档位；加号菜单里可以切换预设（如学习、喵）或编辑提示词。", demoUser: "用老师的方式讲解一下", demoAi: "好的，当前已切换到「学习」预设，思考强度为高。" },
        { title: "思考过程与上下文压缩", desc: "思考过程显示在回复气泡上方，可点击折叠展开；上下文过长时支持手动或自动压缩并保留原话。", demoUser: "总结前面讨论的重点", demoAi: "前情摘要：我们讨论了…（历史原文完整保留）" },
        { title: "工具：绘图、记忆与文生图", desc: "支持本地交互函数图、跨会话记忆、文生图（设置中指定图片模型）以及联网搜索与来源阅读。", demoUser: "画一下 sin(x) 和 x² 的图像", demoAi: "已为你生成交互坐标图，点击可缩放查看：" },
        { title: "模型设置与数据备份", desc: "模型管理里支持 Responses / Chat / Anthropic 三协议，密钥默认星号隐藏；设置里可导出聊天、导入预设与查看余额。", demoUser: "配置好了，开始吧！", demoAi: "点击「开始使用 PenChat」立即体验！" },
      ],
    };
  },
  methods: {
    go(i: number) {
      this.idx = i;
      this.slideX = 60;
      if (this.animTimer) clearInterval(this.animTimer);
      let step = 0;
      this.animTimer = setInterval(() => {
        step++;
        this.slideX = Math.max(0, 60 - step * 10);
        if (step >= 6) clearInterval(this.animTimer);
      }, 18);
    },
    finish() { this.$emit("done"); },
  },
  beforeDestroy() { if (this.animTimer) clearInterval(this.animTimer); },
};
</script>

<style>
.obRoot { display: flex; flex-direction: column; width: 960px; height: 266px; background-color: #F7F3EB; align-items: center; }
.obTop { flex-direction: row; justify-content: space-between; width: 920px; height: 30px; align-items: center; margin-top: 8px; }
.obStep { font-size: 13px; color: #3B38A5; }
.obSkip { font-size: 13px; color: #7A7267; padding: 4px 8px; }
.obCard { width: 860px; height: 172px; background-color: #F7F3EB; border-radius: 18px; padding: 12px 16px; border-width: 1px; border-color: #F2EDE3; }
.obTitle { font-size: 20px; font-weight: 700; color: #201B16; }
.obDesc { font-size: 13px; color: #7A7267; margin-top: 4px; }
.obDemo { margin-top: 8px; }
.obBubbleA { background-color: #5B57D6; border-radius: 12px; padding: 5px 10px; align-self: flex-end; margin-bottom: 5px; max-width: 65%; }
.obBubbleB { background-color: #EFEAE0; border-radius: 12px; padding: 5px 10px; max-width: 70%; }
.obBubbleText { font-size: 13px; color: #201B16; }
.obBtns { flex-direction: row; justify-content: center; margin-top: 8px; gap: 10px; }
</style>
