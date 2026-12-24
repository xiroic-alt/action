import { defineApp } from "@openfalcon/sdk";
import IndexPage from "./pages/index.vue";

export default defineApp({
  name: "PenChat OF",
  version: "0.1.0",
  pages: {
    index: async () => IndexPage,
  },
});
