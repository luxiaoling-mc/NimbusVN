import fs from '@ohos.file.fs';
import { preferences } from '@kit.ArkData';
import { common } from '@kit.AbilityKit';

export interface GameItem {
  path: string;
  name: string;
  autoEngine: string;
}

export interface GameConfig {
  engine: string;
  startup: string;
  args: string;
  backend: string;
  platform: string;
  isolated: boolean;
  tags: string;
}

export interface HistoryItem {
  path: string;
  name: string;
  engine: string;
  lastPlayed: number;
  playCount: number;
}

export interface LauncherSettings {
  gameRoot: string;
  scanDepth: number;
  defaultIsolated: boolean;
}

interface ConfigEntry {
  path: string;
  config: GameConfig;
}

interface StoredState {
  settings: LauncherSettings;
  configs: ConfigEntry[];
  history: HistoryItem[];
}

export interface LaunchPlan {
  gamePath: string;
  engine: string;
  saveDir: string;
  args: string;
}

export function emptyConfig(): GameConfig {
  return {
    engine: '',
    startup: '',
    args: '',
    backend: 'auto',
    platform: 'android',
    isolated: false,
    tags: ''
  };
}

export function engineLabel(engine: string): string {
  if (engine === 'artemis') return 'PFS';
  if (engine === 'onscripter') return 'ONS';
  return 'XP3';
}

export function engineName(engine: string): string {
  if (engine === 'artemis') return 'artemis';
  if (engine === 'onscripter') return 'onscripter';
  return 'krkr';
}

export function defaultStartup(engine: string): string {
  if (engine === 'artemis') return 'root.pfs';
  if (engine === 'onscripter') return 'nscript.dat';
  return 'data.xp3';
}

export function normalizeEngine(id: string): string {
  const v = id.trim().toLowerCase();
  if (v === 'krkr' || v === 'xp3' || v === 'tjs') return 'krkr';
  if (v === 'artemis' || v === 'pfs') return 'artemis';
  if (v === 'ons' || v === 'onscripter' || v === 'nscripter' || v === 'nscript') return 'onscripter';
  return '';
}

function baseName(path: string): string {
  const p = path.endsWith('/') ? path.substring(0, path.length - 1) : path;
  const idx = p.lastIndexOf('/');
  return idx >= 0 ? p.substring(idx + 1) : p;
}

function safeName(name: string): string {
  return name.trim().replace(/[\\/:*?"<>|\s]+/g, '_');
}

export function hashPath(path: string): string {
  let h = 0x811c9dc5;
  for (let i = 0; i < path.length; i++) {
    h ^= path.charCodeAt(i);
    h = Math.imul(h, 0x01000193);
  }
  const hex = (h >>> 0).toString(16);
  return '00000000'.substring(hex.length) + hex;
}

export class GameLibrary {
  private pref: preferences.Preferences | null = null;
  private scanVisited: number = 0;
  private state: StoredState = {
    settings: { gameRoot: '', scanDepth: 2, defaultIsolated: false },
    configs: [],
    history: []
  };

  async load(context: common.UIAbilityContext): Promise<void> {
    try {
      this.pref = await preferences.getPreferences(context, 'nimbusvn_launcher');
      const text = await this.pref.get('state', '') as string;
      if (text.length > 0) {
        const parsed = JSON.parse(text) as StoredState;
        if (parsed.settings) {
          this.state.settings = parsed.settings;
        }
        if (parsed.configs) this.state.configs = parsed.configs;
        if (parsed.history) this.state.history = parsed.history;
      }
    } catch (e) {
      console.error('GameLibrary load failed: ' + JSON.stringify(e));
    }
  }

  async save(): Promise<void> {
    if (!this.pref) return;
    try {
      await this.pref.put('state', JSON.stringify(this.state));
      await this.pref.flush();
    } catch (e) {
      console.error('GameLibrary save failed: ' + JSON.stringify(e));
    }
  }

  getSettings(): LauncherSettings {
    return this.state.settings;
  }

  getHistory(): HistoryItem[] {
    return this.state.history;
  }

  getConfig(path: string): GameConfig {
    for (const entry of this.state.configs) {
      if (entry.path === path) {
        return entry.config;
      }
    }
    return emptyConfig();
  }

  setConfig(path: string, config: GameConfig): void {
    for (const entry of this.state.configs) {
      if (entry.path === path) {
        entry.config = config;
        this.save();
        return;
      }
    }
    this.state.configs.push({ path: path, config: config });
    this.save();
  }

  resolvedEngine(game: GameItem): string {
    const override = normalizeEngine(this.getConfig(game.path).engine);
    return override.length > 0 ? override : game.autoEngine;
  }

  recordHistory(game: GameItem, engine: string): void {
    const now = Date.now();
    for (const item of this.state.history) {
      if (item.path === game.path && item.engine === engine) {
        item.lastPlayed = now;
        item.playCount += 1;
        item.name = game.name;
        this.save();
        return;
      }
    }
    const entry: HistoryItem = {
      path: game.path,
      name: game.name,
      engine: engine,
      lastPlayed: now,
      playCount: 1
    };
    this.state.history.unshift(entry);
    if (this.state.history.length > 50) {
      this.state.history.splice(50);
    }
    this.save();
  }

  detectEngineAuto(path: string): string {
    let names: string[] = [];
    try {
      names = fs.listFileSync(path);
    } catch (e) {
      return '';
    }
    let xp3 = false;
    let pfs = false;
    let ons = false;
    for (const name of names) {
      const lower = name.toLowerCase();
      if (lower.endsWith('.xp3') || lower === 'startup.tjs') {
        xp3 = true;
      } else if (lower.endsWith('.pfs') || lower === 'system.ini') {
        pfs = true;
      } else if (lower === 'nscript.dat' || lower === 'nscript.___' ||
        lower.endsWith('.nsa') || lower.endsWith('.sar')) {
        ons = true;
      }
    }
    if (xp3) return 'krkr';
    if (pfs) return 'artemis';
    if (ons) return 'onscripter';
    return '';
  }

  scanGames(root: string, depth: number): GameItem[] {
    const out: GameItem[] = [];
    if (root.length === 0) return out;
    this.scanVisited = 0;
    this.scanNode(root, Math.max(1, Math.min(6, depth)), out);
    return out;
  }

  private scanNode(dir: string, depth: number, out: GameItem[]): void {
    if (this.scanVisited >= 2000) return;
    this.scanVisited += 1;
    const engine = this.detectEngineAuto(dir);
    if (engine.length > 0) {
      out.push({ path: dir, name: baseName(dir), autoEngine: engine });
      return;
    }
    if (depth <= 1) return;
    let names: string[] = [];
    try {
      names = fs.listFileSync(dir);
    } catch (e) {
      return;
    }
    names.sort();
    for (const name of names) {
      if (this.scanVisited >= 2000) break;
      const child = dir + '/' + name;
      let isDir = false;
      try {
        isDir = fs.statSync(child).isDirectory();
      } catch (e) {
        isDir = false;
      }
      if (isDir) {
        this.scanNode(child, depth - 1, out);
      }
    }
  }

  private findFile(dir: string, preferred: string, suffix: string): string {
    if (preferred.length > 0) {
      try {
        if (fs.statSync(dir + '/' + preferred).isFile()) return preferred;
      } catch (e) {
        // fall through to suffix search
      }
    }
    let names: string[] = [];
    try {
      names = fs.listFileSync(dir);
    } catch (e) {
      return preferred;
    }
    names.sort();
    for (const name of names) {
      if (name.toLowerCase().endsWith(suffix)) return name;
    }
    return preferred;
  }

  saveDirFor(context: common.UIAbilityContext, engine: string, gamePath: string): string {
    const dir = context.filesDir + '/saves/' + engine + '/' + safeName(baseName(gamePath)) + '-' + hashPath(gamePath);
    try {
      fs.mkdirSync(dir, true);
    } catch (e) {
      // already exists
    }
    return dir;
  }

  buildLaunchPlan(context: common.UIAbilityContext, game: GameItem, config: GameConfig): LaunchPlan {
    const engine = normalizeEngine(config.engine).length > 0 ? normalizeEngine(config.engine) : game.autoEngine;
    const saveDir = this.saveDirFor(context, engine, game.path);
    let gamePath = game.path;
    const args: string[] = [];

    if (engine === 'krkr') {
      const startup = this.findFile(game.path, config.startup.length > 0 ? config.startup : 'data.xp3', '.xp3');
      gamePath = game.path + '/' + startup;
      if (config.backend === 'software') args.push('-render=software');
      else if (config.backend === 'opengl') args.push('-render=opengl');
      else if (config.backend === 'vulkan') args.push('-render=vulkan');
    } else if (engine === 'artemis') {
      const pfs = this.findFile(game.path, config.startup.length > 0 ? config.startup : 'root.pfs', '.pfs');
      let hasPfs = false;
      try {
        hasPfs = fs.statSync(game.path + '/' + pfs).isFile();
      } catch (e) {
        hasPfs = false;
      }
      gamePath = hasPfs ? game.path + '/' + pfs : game.path;
      args.push('--platform=' + (config.platform.length > 0 ? config.platform : 'android'));
    } else {
      gamePath = game.path;
    }

    if (config.args.length > 0) args.push(config.args);
    return { gamePath: gamePath, engine: engine, saveDir: saveDir, args: args.join(' ') };
  }
}
