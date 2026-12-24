import { common } from '@kit.AbilityKit';
import { promptAction } from '@kit.ArkUI';
import { GameLibrary, GameItem, GameConfig, HistoryItem, LaunchPlan, emptyConfig, engineLabel, normalizeEngine, defaultStartup, hashPath } from '../utils/GameLibrary';
import { DownloadDirManager } from '../utils/DownloadDirManager';
import { GameView } from '../components/GameView';

@Component
struct ChoiceChip {
  @Prop label: string = '';
  @Prop active: boolean = false;
  onTap: () => void = () => {};

  build() {
    Button(this.label)
      .fontSize(12)
      .fontColor('#FFFFFF')
      .backgroundColor(this.active ? '#3B82F6' : '#2A2F45')
      .height(32)
      .padding({ left: 12, right: 12 })
      .margin({ right: 8, top: 4, bottom: 4 })
      .onClick(() => {
        this.onTap();
      })
  }
}

@Entry
@Component
struct Index {
  @State view: string = 'library';
  @State tab: string = 'library';
  @State gameRoot: string = '';
  @State scanDepth: number = 2;
  @State defaultIsolated: boolean = false;
  @State games: GameItem[] = [];
  @State history: HistoryItem[] = [];
  @State searchText: string = '';
  @State rootInput: string = '';

  @State launchEngine: string = 'krkr';
  @State launchPath: string = '';
  @State launchSaveDir: string = '';
  @State launchArgs: string = '';

  @State detailOpen: boolean = false;
  @State detailPath: string = '';
  @State detailName: string = '';
  @State detailAutoEngine: string = 'krkr';
  @State detailEngine: string = '';
  @State detailStartup: string = '';
  @State detailArgs: string = '';
  @State detailBackend: string = 'auto';
  @State detailPlatform: string = 'android';
  @State detailIsolated: boolean = false;
  @State detailTags: string = '';
  @State detailSaveInfo: string = '';

  private library: GameLibrary = new GameLibrary();
  private context: common.UIAbilityContext | null = null;

  async aboutToAppear(): Promise<void> {
    this.context = getContext(this) as common.UIAbilityContext;
    await this.library.load(this.context);
    const settings = this.library.getSettings();
    this.gameRoot = settings.gameRoot;
    this.scanDepth = settings.scanDepth;
    this.defaultIsolated = settings.defaultIsolated;
    if (this.gameRoot.length === 0) {
      try {
        await DownloadDirManager.getInstance().init(this.context);
        const dir = DownloadDirManager.getInstance().getDownloadDirPath();
        if (dir.length > 0) this.gameRoot = dir;
      } catch (e) {
        // no persisted game dir yet
      }
    }
    this.rootInput = this.gameRoot;
    this.refreshGames();
  }

  private refreshGames(): void {
    this.games = this.library.scanGames(this.gameRoot, this.scanDepth);
    this.history = this.library.getHistory().slice();
  }

  private applyGameRoot(path: string): void {
    const trimmed = path.trim();
    this.gameRoot = trimmed;
    this.rootInput = trimmed;
    this.library.getSettings().gameRoot = trimmed;
    this.library.save();
    this.refreshGames();
  }

  private async chooseDirectory(): Promise<void> {
    if (!this.context) return;
    try {
      await DownloadDirManager.getInstance().init(this.context);
      const dir = await DownloadDirManager.getInstance().pickNewDirectory();
      if (dir.length > 0) {
        this.applyGameRoot(dir);
      }
    } catch (e) {
      promptAction.showToast({ message: '选择目录失败' });
    }
  }

  private setScanDepth(depth: number): void {
    this.scanDepth = Math.max(1, Math.min(6, depth));
    this.library.getSettings().scanDepth = this.scanDepth;
    this.library.save();
    this.refreshGames();
  }

  private setDefaultIsolated(on: boolean): void {
    this.defaultIsolated = on;
    this.library.getSettings().defaultIsolated = on;
    this.library.save();
  }

  private visibleGames(): GameItem[] {
    if (this.searchText.trim().length === 0) return this.games;
    const q = this.searchText.trim().toLowerCase();
    const out: GameItem[] = [];
    for (const g of this.games) {
      const cfg = this.library.getConfig(g.path);
      const tags = cfg.tags.toLowerCase();
      if (g.name.toLowerCase().indexOf(q) >= 0 ||
        g.path.toLowerCase().indexOf(q) >= 0 ||
        tags.indexOf(q) >= 0) {
        out.push(g);
      }
    }
    return out;
  }

  private gameEngineBadge(game: GameItem): string {
    const cfg = this.library.getConfig(game.path);
    const resolved = this.library.resolvedEngine(game);
    return engineLabel(resolved);
  }

  private openDetail(game: GameItem): void {
    const cfg = this.library.getConfig(game.path);
    this.detailPath = game.path;
    this.detailName = game.name;
    this.detailAutoEngine = game.autoEngine;
    this.detailEngine = cfg.engine;
    this.detailStartup = cfg.startup;
    this.detailArgs = cfg.args;
    this.detailBackend = cfg.backend;
    this.detailPlatform = cfg.platform;
    this.detailIsolated = cfg.isolated;
    this.detailTags = cfg.tags;
    this.updateDetailSaveInfo();
    this.detailOpen = true;
  }

  private resolvedDetailEngine(): string {
    const override = normalizeEngine(this.detailEngine);
    return override.length > 0 ? override : this.detailAutoEngine;
  }

  private updateDetailSaveInfo(): void {
    const engine = this.resolvedDetailEngine();
    this.detailSaveInfo = 'files/saves/' + engine + '/<游戏名>-' + hashPath(this.detailPath);
  }

  private collectDetailConfig(): GameConfig {
    const cfg = emptyConfig();
    cfg.engine = this.detailEngine;
    cfg.startup = this.detailStartup.trim();
    cfg.args = this.detailArgs.trim();
    cfg.backend = this.detailBackend;
    cfg.platform = this.detailPlatform;
    cfg.isolated = this.detailIsolated;
    cfg.tags = this.detailTags.trim();
    return cfg;
  }

  private saveDetail(): void {
    const cfg = this.collectDetailConfig();
    this.library.setConfig(this.detailPath, cfg);
    promptAction.showToast({ message: '已保存' });
    this.refreshGames();
  }

  private launchCurrentDetail(): void {
    const cfg = this.collectDetailConfig();
    this.library.setConfig(this.detailPath, cfg);
    this.detailOpen = false;
    const game: GameItem = { path: this.detailPath, name: this.detailName, autoEngine: this.detailAutoEngine };
    this.launchGame(game);
  }

  private launchGame(game: GameItem): void {
    if (!this.context) return;
    const cfg = this.library.getConfig(game.path);
    const plan: LaunchPlan = this.library.buildLaunchPlan(this.context, game, cfg);
    this.library.recordHistory(game, plan.engine);
    this.launchEngine = plan.engine;
    this.launchPath = plan.gamePath;
    this.launchSaveDir = plan.saveDir;
    this.launchArgs = plan.args;
    this.view = 'game';
  }

  private launchHistory(item: HistoryItem): void {
    const game: GameItem = { path: item.path, name: item.name, autoEngine: normalizeEngine(item.engine).length > 0 ? normalizeEngine(item.engine) : 'krkr' };
    this.launchGame(game);
  }

  private formatTime(ms: number): string {
    const d = new Date(ms);
    const pad = (n: number): string => n < 10 ? '0' + n : '' + n;
    return d.getFullYear() + '-' + pad(d.getMonth() + 1) + '-' + pad(d.getDate()) + ' ' +
      pad(d.getHours()) + ':' + pad(d.getMinutes());
  }

  @Builder
  gameCard(item: GameItem) {
    Row() {
      Column() {
        Text(item.name)
          .fontSize(16)
          .fontColor('#FFFFFF')
          .fontWeight(FontWeight.Medium)
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
        Text(item.path)
          .fontSize(11)
          .fontColor('#8A90A6')
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
          .margin({ top: 4 })
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)

      Text(this.gameEngineBadge(item))
        .fontSize(11)
        .fontColor('#93C5FD')
        .backgroundColor('#1E293B')
        .padding({ left: 8, right: 8, top: 3, bottom: 3 })
        .borderRadius(6)
        .margin({ left: 8, right: 8 })

      Button('启动')
        .fontSize(12)
        .height(32)
        .backgroundColor('#2563EB')
        .onClick(() => {
          this.launchGame(item);
        })
    }
    .width('100%')
    .padding(12)
    .backgroundColor('#1B1F30')
    .borderRadius(10)
    .onClick(() => {
      this.openDetail(item);
    })
  }

  @Builder
  libraryPanel() {
    Column() {
      Row() {
        TextInput({ text: this.rootInput, placeholder: '游戏目录路径' })
          .fontSize(13)
          .fontColor('#FFFFFF')
          .placeholderColor('#6B7280')
          .backgroundColor('#12151F')
          .height(38)
          .layoutWeight(1)
          .onChange((value: string) => {
            this.rootInput = value;
          })
        Button('选择')
          .fontSize(12)
          .height(38)
          .margin({ left: 8 })
          .backgroundColor('#374151')
          .onClick(() => {
            this.chooseDirectory();
          })
        Button('扫描')
          .fontSize(12)
          .height(38)
          .margin({ left: 6 })
          .backgroundColor('#2563EB')
          .onClick(() => {
            this.applyGameRoot(this.rootInput);
          })
      }
      .width('100%')
      .padding({ left: 12, right: 12, top: 8, bottom: 6 })

      Row() {
        TextInput({ text: this.searchText, placeholder: '搜索游戏名 / 路径 / 标签' })
          .fontSize(13)
          .fontColor('#FFFFFF')
          .placeholderColor('#6B7280')
          .backgroundColor('#12151F')
          .height(36)
          .layoutWeight(1)
          .onChange((value: string) => {
            this.searchText = value;
          })
      }
      .width('100%')
      .padding({ left: 12, right: 12, bottom: 6 })

      if (this.games.length === 0) {
        Column() {
          Text('没有游戏')
            .fontSize(18)
            .fontColor('#9CA3AF')
          Text('选择游戏目录后点击「扫描」\n支持 XP3/TJS、PFS、ONS 游戏')
            .fontSize(12)
            .fontColor('#6B7280')
            .textAlign(TextAlign.Center)
            .margin({ top: 8 })
        }
        .width('100%')
        .layoutWeight(1)
        .justifyContent(FlexAlign.Center)
      } else {
        List({ space: 8 }) {
          ForEach(this.visibleGames(), (item: GameItem) => {
            ListItem() {
              this.gameCard(item)
            }
          }, (item: GameItem) => item.path)
        }
        .width('100%')
        .layoutWeight(1)
        .padding({ left: 12, right: 12, bottom: 12 })
      }
    }
    .width('100%')
    .layoutWeight(1)
  }

  @Builder
  historyPanel() {
    Column() {
      if (this.history.length === 0) {
        Text('暂无游戏历史记录')
          .fontSize(15)
          .fontColor('#6B7280')
          .margin({ top: 60 })
      } else {
        List({ space: 8 }) {
          ForEach(this.history, (item: HistoryItem) => {
            ListItem() {
              Row() {
                Column() {
                  Text(item.name)
                    .fontSize(15)
                    .fontColor('#FFFFFF')
                  Text(this.formatTime(item.lastPlayed) + ' · 已玩 ' + item.playCount + ' 次')
                    .fontSize(11)
                    .fontColor('#8A90A6')
                    .margin({ top: 4 })
                }
                .layoutWeight(1)
                .alignItems(HorizontalAlign.Start)

                Text(engineLabel(item.engine))
                  .fontSize(11)
                  .fontColor('#93C5FD')
                  .backgroundColor('#1E293B')
                  .padding({ left: 8, right: 8, top: 3, bottom: 3 })
                  .borderRadius(6)
              }
              .width('100%')
              .padding(12)
              .backgroundColor('#1B1F30')
              .borderRadius(10)
              .onClick(() => {
                this.launchHistory(item);
              })
            }
          }, (item: HistoryItem) => item.path + item.engine)
        }
        .width('100%')
        .layoutWeight(1)
        .padding({ left: 12, right: 12, top: 8, bottom: 12 })
      }
    }
    .width('100%')
    .layoutWeight(1)
  }

  @Builder
  settingsPanel() {
    Scroll() {
      Column() {
        Text('目录扫描深度')
          .fontSize(13)
          .fontColor('#9CA3AF')
          .width('100%')
          .margin({ top: 12, bottom: 6 })
        Row() {
          ForEach([1, 2, 3, 4, 5, 6], (depth: number) => {
            Button('' + depth)
              .fontSize(13)
              .height(34)
              .backgroundColor(this.scanDepth === depth ? '#3B82F6' : '#2A2F45')
              .margin({ right: 8 })
              .onClick(() => {
                this.setScanDepth(depth);
              })
          }, (depth: number) => '' + depth)
        }
        .width('100%')

        Row() {
          Column() {
            Text('默认隔离存档')
              .fontSize(14)
              .fontColor('#FFFFFF')
            Text('每个游戏使用应用私有目录，不写游戏目录')
              .fontSize(11)
              .fontColor('#8A90A6')
              .margin({ top: 2 })
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Toggle({ type: ToggleType.Switch, isOn: this.defaultIsolated })
            .onChange((isOn: boolean) => {
              this.setDefaultIsolated(isOn);
            })
        }
        .width('100%')
        .margin({ top: 18 })

        Text('内核识别规则')
          .fontSize(13)
          .fontColor('#9CA3AF')
          .width('100%')
          .margin({ top: 22, bottom: 6 })
        Text('data.xp3 / *.xp3 / startup.tjs → krkr (XP3)\nroot.pfs / *.pfs / system.ini → artemis (PFS)\nnscript.dat / *.nsa / *.sar → onscripter (ONS)')
          .fontSize(12)
          .fontColor('#C7CCDA')
          .lineHeight(20)
          .width('100%')

        Text('操作手势')
          .fontSize(13)
          .fontColor('#9CA3AF')
          .width('100%')
          .margin({ top: 22, bottom: 6 })
        Text('单指轻点 = 左键\n双指轻点 = 右键（菜单）\n双指上下滑 = 滚轮（回想/翻页）\n三指轻点 = 右键\n长按拖动 = 按住左键拖动')
          .fontSize(12)
          .fontColor('#C7CCDA')
          .lineHeight(20)
          .width('100%')
      }
      .padding({ left: 16, right: 16, bottom: 20 })
    }
    .width('100%')
    .layoutWeight(1)
  }

  @Builder
  detailPanel() {
    Column() {
      Row() {
        Text(this.detailName)
          .fontSize(18)
          .fontColor('#FFFFFF')
          .fontWeight(FontWeight.Bold)
          .layoutWeight(1)
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
        Button('关闭')
          .fontSize(12)
          .height(30)
          .backgroundColor('#374151')
          .onClick(() => {
            this.detailOpen = false;
          })
      }
      .width('100%')

      Text(this.detailPath)
        .fontSize(11)
        .fontColor('#8A90A6')
        .width('100%')
        .margin({ top: 4, bottom: 8 })

      Scroll() {
        Column() {
          Text('内核（自动识别：' + engineLabel(this.detailAutoEngine) + '）')
            .fontSize(12)
            .fontColor('#9CA3AF')
            .width('100%')
            .margin({ bottom: 4 })
          Row() {
            ChoiceChip({
              label: '自动',
              active: normalizeEngine(this.detailEngine).length === 0,
              onTap: () => {
                this.detailEngine = '';
                this.updateDetailSaveInfo();
              }
            })
            ChoiceChip({
              label: 'XP3',
              active: normalizeEngine(this.detailEngine) === 'krkr',
              onTap: () => {
                this.detailEngine = 'krkr';
                this.updateDetailSaveInfo();
              }
            })
            ChoiceChip({
              label: 'PFS',
              active: normalizeEngine(this.detailEngine) === 'artemis',
              onTap: () => {
                this.detailEngine = 'artemis';
                this.updateDetailSaveInfo();
              }
            })
            ChoiceChip({
              label: 'ONS',
              active: normalizeEngine(this.detailEngine) === 'onscripter',
              onTap: () => {
                this.detailEngine = 'onscripter';
                this.updateDetailSaveInfo();
              }
            })
          }
          .width('100%')

          if (this.resolvedDetailEngine() === 'krkr') {
            Text('渲染后端')
              .fontSize(12)
              .fontColor('#9CA3AF')
              .width('100%')
              .margin({ top: 10, bottom: 4 })
            Row() {
              ChoiceChip({
                label: '自动',
                active: this.detailBackend === 'auto',
                onTap: () => {
                  this.detailBackend = 'auto';
                }
              })
              ChoiceChip({
                label: '软件',
                active: this.detailBackend === 'software',
                onTap: () => {
                  this.detailBackend = 'software';
                }
              })
              ChoiceChip({
                label: 'GL',
                active: this.detailBackend === 'opengl',
                onTap: () => {
                  this.detailBackend = 'opengl';
                }
              })
            }
            .width('100%')
          }

          if (this.resolvedDetailEngine() === 'artemis') {
            Text('平台（system.ini 段）')
              .fontSize(12)
              .fontColor('#9CA3AF')
              .width('100%')
              .margin({ top: 10, bottom: 4 })
            Row() {
              ChoiceChip({
                label: 'android',
                active: this.detailPlatform === 'android',
                onTap: () => {
                  this.detailPlatform = 'android';
                }
              })
              ChoiceChip({
                label: 'windows',
                active: this.detailPlatform === 'windows',
                onTap: () => {
                  this.detailPlatform = 'windows';
                }
              })
            }
            .width('100%')
          }

          Text('启动文件')
            .fontSize(12)
            .fontColor('#9CA3AF')
            .width('100%')
            .margin({ top: 10, bottom: 4 })
          TextInput({ text: this.detailStartup, placeholder: defaultStartup(this.resolvedDetailEngine()) })
            .fontSize(13)
            .fontColor('#FFFFFF')
            .placeholderColor('#6B7280')
            .backgroundColor('#12151F')
            .height(38)
            .onChange((value: string) => {
              this.detailStartup = value;
            })

          Text('额外启动参数')
            .fontSize(12)
            .fontColor('#9CA3AF')
            .width('100%')
            .margin({ top: 10, bottom: 4 })
          TextInput({ text: this.detailArgs, placeholder: '可选' })
            .fontSize(13)
            .fontColor('#FFFFFF')
            .placeholderColor('#6B7280')
            .backgroundColor('#12151F')
            .height(38)
            .onChange((value: string) => {
              this.detailArgs = value;
            })

          Text('标签（逗号分隔）')
            .fontSize(12)
            .fontColor('#9CA3AF')
            .width('100%')
            .margin({ top: 10, bottom: 4 })
          TextInput({ text: this.detailTags, placeholder: '可选' })
            .fontSize(13)
            .fontColor('#FFFFFF')
            .placeholderColor('#6B7280')
            .backgroundColor('#12151F')
            .height(38)
            .onChange((value: string) => {
              this.detailTags = value;
            })

          Row() {
            Column() {
              Text('隔离存档')
                .fontSize(14)
                .fontColor('#FFFFFF')
              Text(this.detailSaveInfo)
                .fontSize(10)
                .fontColor('#8A90A6')
                .margin({ top: 2 })
                .maxLines(1)
                .textOverflow({ overflow: TextOverflow.Ellipsis })
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Toggle({ type: ToggleType.Switch, isOn: this.detailIsolated })
              .onChange((isOn: boolean) => {
                this.detailIsolated = isOn;
              })
          }
          .width('100%')
          .margin({ top: 14 })

          Row() {
            Button('保存')
              .fontSize(14)
              .height(42)
              .backgroundColor('#374151')
              .layoutWeight(1)
              .onClick(() => {
                this.saveDetail();
              })
            Button('启动游戏')
              .fontSize(14)
              .height(42)
              .backgroundColor('#2563EB')
              .layoutWeight(1)
              .margin({ left: 10 })
              .onClick(() => {
                this.launchCurrentDetail();
              })
          }
          .width('100%')
          .margin({ top: 18 })
        }
        .width('100%')
      }
      .layoutWeight(1)
    }
    .width('90%')
    .height('82%')
    .padding(16)
    .backgroundColor('#1E2233')
    .borderRadius(16)
  }

  build() {
    if (this.view === 'game') {
      GameView({
        engine: this.launchEngine,
        gamePath: this.launchPath,
        saveDir: this.launchSaveDir,
        extraArgs: this.launchArgs,
        onExit: () => {
          this.view = 'library';
          this.refreshGames();
        }
      })
    } else {
      Stack() {
        Column() {
          Row() {
            Text('NimbusVN')
              .fontSize(20)
              .fontWeight(FontWeight.Bold)
              .fontColor('#60A5FA')
              .layoutWeight(1)
            Text('krkr · artemis · onscripter')
              .fontSize(11)
              .fontColor('#8A90A6')
          }
          .width('100%')
          .padding({ left: 16, right: 16, top: 12, bottom: 10 })

          Row() {
            Button('游戏库')
              .fontSize(14)
              .layoutWeight(1)
              .height(36)
              .backgroundColor(this.tab === 'library' ? '#2563EB' : '#1B1F30')
              .onClick(() => {
                this.tab = 'library';
              })
            Button('历史')
              .fontSize(14)
              .layoutWeight(1)
              .height(36)
              .margin({ left: 8 })
              .backgroundColor(this.tab === 'history' ? '#2563EB' : '#1B1F30')
              .onClick(() => {
                this.tab = 'history';
                this.history = this.library.getHistory().slice();
              })
            Button('设置')
              .fontSize(14)
              .layoutWeight(1)
              .height(36)
              .margin({ left: 8 })
              .backgroundColor(this.tab === 'settings' ? '#2563EB' : '#1B1F30')
              .onClick(() => {
                this.tab = 'settings';
              })
          }
          .width('100%')
          .padding({ left: 12, right: 12, bottom: 6 })

          if (this.tab === 'library') {
            this.libraryPanel()
          } else if (this.tab === 'history') {
            this.historyPanel()
          } else {
            this.settingsPanel()
          }
        }
        .width('100%')
        .height('100%')
        .backgroundColor('#121420')

        if (this.detailOpen) {
          this.detailPanel()
        }
      }
      .width('100%')
      .height('100%')
    }
  }
}
