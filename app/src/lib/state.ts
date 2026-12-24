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

function animateVal(getter: () => number, setter: (v: number) => void, target: number, durationMs = 220, easeOut = true, onDone?: () => void) {
  const start = getter();
  const t0 = Date.now();
  const task = {
    step(_dt: number) {
      const t = Math.min(1, (Date.now() - t0) / durationMs);
      const e = easeOut ? 1 - Math.pow(1 - t, 3) : t;
      setter(start + (target - start) * e);
      if (t >= 1) {
        if (onDone) onDone();
        return false;
      }
      return true;
    },
  };
  animTasks.push(task);
  ensureLoop();
}

export function openDrawer() {
  appState.historyDrawerOpen = true;
  animateVal(() => appState.drawerX, (v) => { appState.drawerX = v; }, 0, 240);
  animateVal(() => appState.maskOpacity, (v) => { appState.maskOpacity = v; }, 1, 200);
}
export function closeDrawer(onDone?: () => void) {
  animateVal(() => appState.drawerX, (v) => { appState.drawerX = v; }, -360, 210, true, () => {
    appState.historyDrawerOpen = false;
    if (onDone) onDone();
  });
  animateVal(() => appState.maskOpacity, (v) => { appState.maskOpacity = v; }, 0, 200);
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
  appState.modalScale = 0.92; appState.modalOpacity = 0;
  animateVal(() => appState.modalScale, (v) => { appState.modalScale = v; }, 1, 180);
  animateVal(() => appState.modalOpacity, (v) => { appState.modalOpacity = v; }, 1, 160);
}
export function closeModal() {
  const done = appState.modal;
  animateVal(() => appState.modalScale, (v) => { appState.modalScale = v; }, 0.94, 120);
  animateVal(() => appState.modalOpacity, (v) => { appState.modalOpacity = v; }, 0, 120, true, () => {
    appState.modal = null;
  });
}

let toastSeq = 1;
export function toast(msg: string, ms = 2200) {
  const id = "t" + toastSeq++;
  appState.toastList = [...appState.toastList.slice(-2), { id, text: msg, opacity: 1 }];
  setTimeout(() => {
    appState.toastList = appState.toastList.filter((t) => t.id !== id);
  }, ms);
}

export function vibrateFeedback() { /* 预留 */ }
