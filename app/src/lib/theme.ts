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
  bg: "#E9E3D4", surface: "#FFFFFF", card: "#DCD5C3", border: "#B9AF98",
  ink: "#141210", sub: "#4E483F", faint: "#6F685C",
  accent: "#352FB0", accentSoft: "#CFCBF5", onAccent: "#FFFFFF",
  danger: "#9E1710", dangerSoft: "#F6D3CF", ok: "#1B6421",
  inputBg: "#FFFFFF", scrim: "rgba(20,18,14,0.5)", panel: "rgba(255,255,255,0.97)",
};

const DARK: Tokens = {
  bg: "#08090B", surface: "#15171C", card: "#22252C", border: "#3D434F",
  ink: "#F7F5F0", sub: "#BDB8AD", faint: "#918C82",
  accent: "#A9A5FF", accentSoft: "#33345C", onAccent: "#08090B",
  danger: "#FFA199", dangerSoft: "#45201F", ok: "#8CE6A0",
  inputBg: "#1C1F26", scrim: "rgba(0,0,0,0.7)", panel: "rgba(21,23,28,0.97)",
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
