export interface ModelConfig {
  id: string; providerId: string; name: string; displayName: string;
  contextBudget: number; maxInputTokens?: number | null; vision: boolean;
  reasoning: boolean; efforts: string[]; summary: boolean; disableReasoning: boolean;
  toolSupport: string; maxOutputTokens?: number | null; enabled: boolean; isDefault: boolean;
  meta: any;
}

export interface ProviderMeta {
  defaultEffort?: string; balanceVendor?: string; modelAdapter?: string;
  maxOutputTokens?: number; timeoutSeconds?: number;
  compatibility?: { enabled?: boolean; streaming?: boolean; usage?: boolean; summary?: boolean; replay?: boolean };
  anthropic?: { authHeader?: "x-api-key" | "bearer"; version?: string; maxTokens?: number };
}

export interface Provider {
  id: string; name: string; api: "chat" | "responses" | "anthropic";
  baseUrl: string; apiKey: string; enabled: boolean;
  models: string[]; modelConfigs?: ModelConfig[];
  meta?: ProviderMeta;
}

export interface Preset {
  id: string; name: string; promptMode: "inherit" | "custom" | "clear";
  prompt: string; modelId: string; modelWhen: "empty" | "always";
  effort: string; effortWhen: "empty" | "always"; compressionModelId: string;
}

export interface Msg {
  id: string; sessionId: string; seq: number;
  role: "user" | "assistant" | "system"; status?: "ok" | "error" | "streaming";
  createdAt: number; providerId?: string; modelId?: string;
  text: string; reasoning?: string;
  parentId?: string; activeBranch?: boolean;
  meta: {
    images?: string[]; toolCalls?: any[]; toolResults?: any[];
    sources?: { title?: string; url: string }[];
    usage?: { input?: number; output?: number; reasoning?: number; total?: number };
    reasoningMs?: number; retryGroupId?: string; retryCount?: number; retryIndex?: number;
    plot?: { curves: string[]; exprs: string[]; xmin: number; xmax: number; title?: string };
    generatedImage?: string; [k: string]: any;
  };
}

export interface ChatSession {
  id: string; title: string; status: "active" | "archived" | "branch";
  createdAt: number; updatedAt: number; lastMessageAt: number;
  defaultProviderId: string; defaultModelId: string;
  messageCount: number; previewText: string; pinnedAt: number;
  meta: {
    presetId?: string; effort?: string; webSearch?: string; memoryPaused?: boolean;
    compression?: { summary: string; coveredCount: number; archiveId?: string; ratio?: number };
    [k: string]: any;
  };
}

export interface Settings {
  theme: "dark" | "light"; fontPercent: number; uiScalePercent: number; refreshHz: number;
  reasoningDisplay: "collapsed" | "during" | "always";
  autoTitle: boolean; titleModel: string;
  autoCompress: boolean; compressPercent: number;
  autoSendImage: boolean; historyTimeDisplay: "time" | "title" | "off";
  editMode: "ask" | "archive" | "overwrite"; retryArchivePrompt: boolean;
  pullSensitivity: number; newChatWeb: "on" | "off" | "recent"; lastWebEnabled: boolean;
  plotEnabled: boolean; memoryEnabled: boolean; imageGenProvider: string; imageGenModel: string;
  imageGenApi: "openai" | "gemini"; imageGenUrl: string; imageGenSize: string; imageGenConfirm: "ask" | "auto";
  imageGenApiKey: string;
  httpIdleSeconds: number; persistentExportDir: boolean;
  presetEnabled: boolean; gripLeft: boolean; ocrMultiline: boolean;
  onboarded: boolean; autoSendCaptured: boolean; cameraOrientation: number;
  [k: string]: any;
}

export function defaultSettings(): Settings {
  return {
    theme: "dark", fontPercent: 118, uiScalePercent: 100, refreshHz: 60,
    reasoningDisplay: "during", autoTitle: true, titleModel: "",
    autoCompress: true, compressPercent: 75, autoSendImage: false, historyTimeDisplay: "time",
    editMode: "ask", retryArchivePrompt: false, pullSensitivity: 0,
    newChatWeb: "on", lastWebEnabled: true, plotEnabled: true, memoryEnabled: true,
    imageGenProvider: "", imageGenModel: "", imageGenApi: "openai", imageGenUrl: "", imageGenSize: "1024x1024",
    imageGenConfirm: "ask", imageGenApiKey: "",
    httpIdleSeconds: 90, persistentExportDir: false, presetEnabled: true, gripLeft: false,
    ocrMultiline: false, onboarded: false, autoSendCaptured: false, cameraOrientation: 0,
  };
}

export const EFFORT_LABELS: Record<string, string> = {
  api_default: "API默认", none: "关闭思考", minimal: "极低", low: "低", medium: "中",
  high: "高", xhigh: "极高", max: "最大",
};
