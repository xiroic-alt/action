// Single source of truth for colours. The OpenFalcon CSS parser ignores
// descendant selectors, so every themed colour is bound as an inline style.
export interface Tokens {
  bg: string; surface: string; card: string; border: string;
  ink: string; sub: string; faint: string;
  accent: string; accentSoft: string; onAccent: string;
  danger: string; dangerSoft: string; ok: string;
  inputBg: string; scrim: string; panel: string;
}

const LIGHT: Tokens = {
  bg: "#DDD4BC", surface: "#FFFFFF", card: "#BFB392", border: "#7F755D",
  ink: "#0E0D0B", sub: "#332E28", faint: "#4C453B",
  accent: "#2A2499", accentSoft: "#C6C1F0", onAccent: "#FFFFFF",
  danger: "#8C100A", dangerSoft: "#F2C9C4", ok: "#0B4A11",
  inputBg: "#FFFFFF", scrim: "rgba(14,13,11,0.55)", panel: "rgba(255,255,255,0.97)",
};

const DARK: Tokens = {
  bg: "#040506", surface: "#20252E", card: "#343B49", border: "#68738A",
  ink: "#FFFFFF", sub: "#DCD7CD", faint: "#ADA79C",
  accent: "#B8B4FF", accentSoft: "#45467A", onAccent: "#040506",
  danger: "#FFB5AE", dangerSoft: "#5A2521", ok: "#9FEFB2",
  inputBg: "#272D38", scrim: "rgba(0,0,0,0.72)", panel: "rgba(32,37,46,0.97)",
};

export function tokens(theme?: string): Tokens {
  return theme === "dark" ? DARK : LIGHT;
}

// Glyphs verified present in the pen's HarmonyOS Sans SC. Anything outside the
// font renders blank, so icons use these characters or plain CSS shapes only.
export const GLYPH = {
  menu: "≡", close: "×", back: "‹", next: "›", up: "↑", left: "←", right: "→",
  down: "▼", upTri: "▲", check: "√", star: "★", dot: "●", ring: "○",
  box: "□", boxOn: "■", plus: "＋", stop: "■",
} as const;

// Pages keep their own `dark` computed; these read it and stay in sync.
export const themeMixin = {
  computed: {
    t(): Tokens { return tokens(this.dark ? "dark" : "light"); },
    tBg(): any { return { backgroundColor: this.t.bg }; },
    tSurface(): any { return { backgroundColor: this.t.surface, borderColor: this.t.border }; },
    tCard(): any { return { backgroundColor: this.t.card }; },
    tText(): any { return { color: this.t.ink }; },
    tSub(): any { return { color: this.t.sub }; },
    tAccent(): any { return { color: this.t.accent }; },
    tAccentBg(): any { return { backgroundColor: this.t.accentSoft }; },
    chip(): any { return { backgroundColor: this.t.accentSoft, color: this.t.accent }; },
    panel(): any { return { backgroundColor: this.t.panel, borderColor: this.t.border }; },
    primary(): any { return { backgroundColor: this.t.accent, color: this.t.onAccent }; },
    danger(): any { return { backgroundColor: this.t.dangerSoft, color: this.t.danger }; },
  },
};
