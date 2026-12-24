import { defineApp } from "@openfalcon/sdk";
import IndexPage from "./pages/index.vue";

export default defineApp({
  name: "PenChat OF",
  version: "0.2.0",
  pages: {
    index: async () => IndexPage,
  },
  onHide() {
    // 切到后台时关闭抽屉与弹窗（保留聊天）
  },
});
