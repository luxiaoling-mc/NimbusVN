import krkr from 'libkrkr.so';
import artemis from 'libartemis.so';
import onscripter from 'libonscripter.so';
import display from '@ohos.display';
import { hilog } from '@kit.PerformanceAnalysisKit';

const TAG = 'NimbusGameView';
const DOMAIN = 0x3200;

@Component
export struct GameView {
  @Prop engine: string = 'krkr';
  @Prop gamePath: string = '';
  @Prop saveDir: string = '';
  @Prop extraArgs: string = '';
  onExit: () => void = () => {};

  private xComponentId: string = 'xcomponent_game';
  private xComponentController: XComponentController = new XComponentController();
  private density: number = 1;
  private engineInited: boolean = false;
  private surfaceReady: boolean = false;
  private pendingW: number = 0;
  private pendingH: number = 0;
  private startedAt: number = 0;
  private timerId: number = -1;
  private stopped: boolean = false;

  aboutToAppear(): void {
    try {
      this.density = display.getDefaultDisplaySync().densityPixels;
    } catch (e) {
      this.density = 1;
    }
    this.startedAt = Date.now();
    this.callSetSaveDir(this.saveDir);
    this.callSetEngineArgs(this.extraArgs);
    this.engineInited = this.callInitEngine(this.gamePath);
    hilog.info(DOMAIN, TAG, 'engine=%{public}s init=%{public}d path=%{public}s',
      this.engine, this.engineInited ? 1 : 0, this.gamePath);

    this.timerId = setInterval(() => {
      if (!this.engineInited || this.stopped) return;
      if (Date.now() - this.startedAt < 2500) return;
      if (!this.callIsRunning()) {
        this.finishAndExit();
      }
    }, 600);
  }

  aboutToDisappear(): void {
    this.stopEngine();
  }

  private finishAndExit(): void {
    if (this.stopped) return;
    this.stopEngine();
    this.onExit();
  }

  private stopEngine(): void {
    if (this.stopped) return;
    this.stopped = true;
    if (this.timerId >= 0) {
      clearInterval(this.timerId);
      this.timerId = -1;
    }
    if (this.engineInited) {
      try {
        this.callShutdown();
      } catch (e) {
        hilog.error(DOMAIN, TAG, 'shutdown failed: %{public}s', String(e));
      }
    }
  }

  private libraryName(): string {
    if (this.engine === 'artemis') return 'artemis';
    if (this.engine === 'onscripter') return 'onscripter';
    return 'krkr';
  }

  private callSetSaveDir(dir: string): void {
    try {
      if (this.engine === 'artemis') artemis.setSaveDir(dir);
      else if (this.engine === 'onscripter') onscripter.setSaveDir(dir);
      else krkr.setSaveDir(dir);
    } catch (e) {
      hilog.error(DOMAIN, TAG, 'setSaveDir: %{public}s', String(e));
    }
  }

  private callSetEngineArgs(args: string): void {
    try {
      if (this.engine === 'artemis') artemis.setEngineArgs(args);
      else if (this.engine === 'onscripter') onscripter.setEngineArgs(args);
      else krkr.setEngineArgs(args);
    } catch (e) {
      hilog.error(DOMAIN, TAG, 'setEngineArgs: %{public}s', String(e));
    }
  }

  private callInitEngine(path: string): boolean {
    try {
      if (this.engine === 'artemis') return artemis.initEngine(path);
      if (this.engine === 'onscripter') return onscripter.initEngine(path);
      return krkr.initEngine(path);
    } catch (e) {
      hilog.error(DOMAIN, TAG, 'initEngine: %{public}s', String(e));
      return false;
    }
  }

  private callSetSurface(sid: string): void {
    try {
      if (this.engine === 'artemis') artemis.setSurface(sid);
      else if (this.engine === 'onscripter') onscripter.setSurface(sid);
      else krkr.setSurface(sid);
    } catch (e) {
      hilog.error(DOMAIN, TAG, 'setSurface: %{public}s', String(e));
    }
  }

  private callUpdateWindowSize(w: number, h: number): void {
    try {
      if (this.engine === 'artemis') artemis.updateWindowSize(w, h);
      else if (this.engine === 'onscripter') onscripter.updateWindowSize(w, h);
      else krkr.updateWindowSize(w, h);
    } catch (e) {
      hilog.error(DOMAIN, TAG, 'updateWindowSize: %{public}s', String(e));
    }
  }

  private callTouch(type: number, id: number, x: number, y: number): void {
    try {
      if (this.engine === 'artemis') artemis.sendTouchEvent(type, id, x, y);
      else if (this.engine === 'onscripter') onscripter.sendTouchEvent(type, id, x, y);
      else krkr.sendTouchEvent(type, id, x, y);
    } catch (e) {
      // ignore input errors
    }
  }

  private callMouse(type: number, x: number, y: number, button: number): void {
    try {
      if (this.engine === 'artemis') artemis.sendMouseEvent(type, x, y, button);
      else if (this.engine === 'onscripter') onscripter.sendMouseEvent(type, x, y, button);
      else krkr.sendMouseEvent(type, x, y, button);
    } catch (e) {
      // ignore input errors
    }
  }

  private callIsRunning(): boolean {
    try {
      if (this.engine === 'artemis') return artemis.isRunning();
      if (this.engine === 'onscripter') return onscripter.isRunning();
      return krkr.isRunning();
    } catch (e) {
      return false;
    }
  }

  private callShutdown(): void {
    if (this.engine === 'artemis') artemis.shutdown();
    else if (this.engine === 'onscripter') onscripter.shutdown();
    else krkr.shutdown();
  }

  private touchType(type: TouchType): number {
    if (type === TouchType.Down) return 0;
    if (type === TouchType.Up) return 1;
    if (type === TouchType.Move) return 2;
    return 3;
  }

  build() {
    Stack() {
      XComponent({
        id: this.xComponentId,
        type: XComponentType.SURFACE,
        libraryname: this.libraryName(),
        controller: this.xComponentController
      })
        .onLoad((): void => {
          try {
            const sid = this.xComponentController.getXComponentSurfaceId();
            this.surfaceReady = true;
            this.callSetSurface(sid);
            if (this.pendingW > 0 && this.pendingH > 0) {
              this.callUpdateWindowSize(this.pendingW, this.pendingH);
            }
          } catch (e) {
            hilog.error(DOMAIN, TAG, 'surface: %{public}s', String(e));
          }
        })
        .onAreaChange((oldArea: Area, newArea: Area): void => {
          const wPx = Math.round((newArea.width as number) * this.density);
          const hPx = Math.round((newArea.height as number) * this.density);
          if (wPx > 0 && hPx > 0) {
            this.pendingW = wPx;
            this.pendingH = hPx;
            if (this.surfaceReady) {
              this.callUpdateWindowSize(wPx, hPx);
            }
          }
        })
        .width('100%')
        .height('100%')
        .onTouch((event: TouchEvent): void => {
          if (!this.engineInited) return;
          const type = this.touchType(event.type);
          for (const ct of event.changedTouches) {
            const x = Math.round(ct.x * this.density);
            const y = Math.round(ct.y * this.density);
            this.callTouch(type, ct.id, x, y);
          }
        })
        .onMouse((event: MouseEvent): void => {
          if (!this.engineInited) return;
          const x = Math.round(event.x * this.density);
          const y = Math.round(event.y * this.density);
          let button = 1;
          if (event.button === MouseButton.Right) button = 3;
          else if (event.button === MouseButton.Middle) button = 2;
          if (event.action === MouseAction.Press) {
            this.callMouse(0, x, y, button);
          } else if (event.action === MouseAction.Release) {
            this.callMouse(1, x, y, button);
          } else if (event.action === MouseAction.Move) {
            this.callMouse(2, x, y, 0);
          }
        })

      Row() {
        Text('≡')
          .fontSize(24)
          .fontColor('#FFFFFF')
          .padding({ left: 14, right: 14, top: 2, bottom: 4 })
      }
      .position({ x: 12, y: 12 })
      .backgroundColor('#88000000')
      .borderRadius(20)
      .onClick((): void => {
        this.finishAndExit();
      })
    }
    .width('100%')
    .height('100%')
    .backgroundColor('#000000')
  }
}
