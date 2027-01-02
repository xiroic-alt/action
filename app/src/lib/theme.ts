// Single source of truth for colours. The OpenFalcon CSS parser ignores
// descendant selectors, so every themed colour is bound as an inline style.
export interface Tokens {
  bg: string; surface: string; card: string; border: string;
  ink: string; sub: string; faint: string;
  accent: string; accentSoft: string; onAccent: string;
  danger: string; dangerSoft: string; ok: string;
  inputBg: string; scrim: string;
}

const LIGHT: Tokens = {
  bg: "#F4F1EA", surface: "#FFFFFF", card: "#ECE8DF", border: "#DFD9CC",
  ink: "#1B1915", sub: "#6A6358", faint: "#9A9287",
  accent: "#4A45C4", accentSoft: "#E3E1FA", onAccent: "#FFFFFF",
  danger: "#B3261E", dangerSoft: "#FBE4E2", ok: "#2E7D32",
  inputBg: "#FFFFFF", scrim: "rgba(20,18,14,0.45)",
};

const DARK: Tokens = {
  bg: "#0F1013", surface: "#1A1C21", card: "#24272E", border: "#2F333C",
  ink: "#F2F0EA", sub: "#A6A196", faint: "#7C776E",
  accent: "#8D88FF", accentSoft: "#2A2B47", onAccent: "#11121A",
  danger: "#FF8F87", dangerSoft: "#3A2022", ok: "#7BD88F",
  inputBg: "#20232A", scrim: "rgba(0,0,0,0.62)",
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
    primary(): any { return { backgroundColor: this.t.accent, color: this.t.onAccent }; },
    danger(): any { return { backgroundColor: this.t.dangerSoft, color: this.t.danger }; },
  },
};
