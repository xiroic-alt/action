// The official MdDialog draws its colours from @openfalcon/ui's shared palette
// (pure-black by default). Re-point that palette at the app's own tokens so the
// dialog follows the light/dark setting instead of fighting it.
import { useMdColors } from "@openfalcon/ui";

const BASE = { ...(useMdColors() as any) };

const LIGHT: any = {
  ...BASE,
  primary: "#2A2499", onPrimary: "#FFFFFF",
  error: "#8C100A", onError: "#FFFFFF",
  surfaceContainerHigh: "#FFFFFF", surfaceContainerHighest: "#E4E0D6",
  onSurface: "#0E0D0B", onSurfaceVariant: "#35302A",
  outlineVariant: "#8F897C",
};

const DARK: any = {
  ...BASE,
  primary: "#B8B4FF", onPrimary: "#040506",
  error: "#FFB5AE", onError: "#040506",
  surfaceContainerHigh: "#20252E", surfaceContainerHighest: "#343B49",
  onSurface: "#FFFFFF", onSurfaceVariant: "#DCD7CD",
  outlineVariant: "#68738A",
};

export function applyMdTheme(theme?: string): void {
  try {
    Object.assign(useMdColors() as any, theme === "dark" ? DARK : LIGHT);
  } catch { /* palette is optional */ }
}
