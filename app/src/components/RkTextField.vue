<template>
  <div class="rkInputWrap">
    <text v-if="label" class="rkInputLabel">{{ label }}</text>
    <div class="rkInput" @click="edit">
      <text class="rkInputText" :class="value ? '' : 'rkInputPlaceholder'">{{ value || placeholder }}</text>
    </div>
  </div>
</template>

<script lang="ts">
import { openIme } from "@openfalcon/sdk";

export default {
  name: "RkTextField",
  props: {
    value: { type: String, default: "" },
    placeholder: { type: String, default: "点击输入…" },
    label: { type: String, default: "" },
    multiline: { type: Boolean, default: false },
    maxLength: { type: Number, default: -1 },
    inputType: { type: String, default: "text" },
    keyboardMode: { type: String, default: "pinyin26" },
  },
  methods: {
    async edit() {
      try {
        const r = await openIme({
          text: this.value || "",
          placeholder: this.placeholder,
          keyboardMode: this.keyboardMode,
          maxLength: this.maxLength > 0 ? this.maxLength : undefined,
          inputType: this.inputType,
        } as any);
        if (r && (r as any).confirmed) {
          this.$emit("input", (r as any).text || "");
          this.$emit("change", (r as any).text || "");
          this.$emit("submit", (r as any).text || "");
        }
      } catch { /* ignore */ }
    },
  },
};
</script>
