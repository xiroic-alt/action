// 全局共享状态 + 真动画引擎（rAF 驱动 transform/opacity）
export interface ToastItem { id: string; text: string; opacity: number }

function makeReactive<T extends Record<string, any>>(obj: T): T {
  const g: any = globalThis as any;
  const V = g.Vue || (g.window && g.window.Vue) || (g.$falcon && g.$falcon.Vue);
  if (V && typeof V.observable === "function") return V.observable(obj);
  return obj;
}

export const appState = makeReactive({
  ready: false,
  page: "chat", // chat | models | settings | historyPage | presets | archives | memory | imageGen | webSources | webSource | sessionInfo | contextSummary | onboarding
  pageStack: [] as { page: string; arg?: any; slideX: number; opacity: number }[],
  pageTransition: { fromX: 0, toX: 0, active: false } as any,
  historyDrawerOpen: false,
  drawerX: -340, // 抽屉水平位移 px（动画驱动）
  maskOpacity: 0,
  addMenuOpen: false,
  modal: null as null | {
    title: string; body?: string; inputPlaceholder?: string; inputValue?: string;
    inputType?: string; confirmText?: string; cancelText?: string; danger?: boolean;
    onConfirm?: (val: string) => void;
    onCancel?: () => void;
  },
  modalScale: 1,
  modalOpacity: 0,
  toastList: [] as ToastItem[],
  modelArg: null as any, // 传给模型/Provider 详情页的参数
  settingsArg: null as any,
  chatArg: null as any,
  pullProgress: 0, // 上拉新建进度 0..100
});

let rafId: any = null;
const animTasks: { step: (dt: number) => boolean }[] = [];

function ensureLoop() {
  if (rafId) return;
  let last = Date.now();
  const tick = () => {
    rafId = null;
    const now = Date.now();
    const dt = Math.min(64, now - last);
    last = now;
    for (let i = animTasks.length - 1; i >= 0; i--) {
      let alive = true;
      try { alive = animTasks[i].step(dt); } catch { alive = false; }
      if (!alive) animTasks.splice(i, 1);
    }
    if (animTasks.length) rafId = setTimeout(tick, 16);
  };
  rafId = setTimeout(tick, 16);
}

// The host pauses JS timers while the display is asleep, so a value that only
// reaches its target through an animation can leave a panel invisible or a
// scrim fully opaque. Every transition therefore lands immediately.
function animateVal(_getter: () => number, setter: (v: number) => void, target: number, _durationMs = 220, _easeOut = true, onDone?: () => void) {
  setter(target);
  if (onDone) onDone();
}

export function openDrawer() {
  appState.historyDrawerOpen = true;
  appState.drawerX = 0;
  appState.maskOpacity = 1;
}
export function closeDrawer(onDone?: () => void) {
  appState.drawerX = -360;
  appState.maskOpacity = 0;
  appState.historyDrawerOpen = false;
  if (onDone) onDone();
}

export function navigatePage(page: string, arg?: any) {
  appState.pageStack.push({ page: appState.page, arg: appState.chatArg, slideX: 0, opacity: 1 });
  appState.page = page;
  if (page === "models") appState.modelArg = arg;
  else if (page === "settings") appState.settingsArg = arg;
  else appState.chatArg = arg;
  // 新页面从右滑入
  appState.pageTransition = { fromX: 120, active: true };
  animateVal(() => appState.pageTransition.fromX, (v) => { appState.pageTransition.fromX = v; }, 0, 220, true, () => {
    appState.pageTransition.active = false;
  });
}

export function goBack(): boolean {
  if (appState.modal) { closeModal(); return true; }
  if (appState.historyDrawerOpen) { closeDrawer(); return true; }
  if (appState.addMenuOpen) { appState.addMenuOpen = false; return true; }
  if (appState.pageStack.length) {
    const prev = appState.pageStack.pop()!;
    appState.page = prev.page;
    appState.pageTransition = { fromX: -80, active: true };
    animateVal(() => appState.pageTransition.fromX, (v) => { appState.pageTransition.fromX = v; }, 0, 200, true, () => {
      appState.pageTransition.active = false;
    });
    return true;
  }
  return false;
}

export function showModal(opts: any) {
  appState.modal = { confirmText: "确定", cancelText: "取消", ...opts, inputValue: opts.inputValue || "" };
  appState.modalScale = 1; appState.modalOpacity = 1;
}
export function closeModal() {
  appState.modal = null;
  appState.modalScale = 1; appState.modalOpacity = 0;
}

let toastSeq = 1;
export function toast(msg: string, ms = 2200) {
  const id = "t" + toastSeq++;
  const now = Date.now();
  const live = appState.toastList.filter((t: any) => now - (t.at || 0) < 2600).slice(-1);
  appState.toastList = [...live, { id, text: msg, opacity: 1, at: now }];
  setTimeout(() => {
    appState.toastList = appState.toastList.filter((t) => t.id !== id);
  }, ms);
}

export function vibrateFeedback() { /* 预留 */ }
