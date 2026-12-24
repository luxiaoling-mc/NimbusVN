import { UIAbility, Want, AbilityConstant } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { BusinessError } from '@kit.BasicServicesKit';

export default class EntryAbility extends UIAbility {
    onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
        hilog.info(0x3200, 'krkr', 'Ability onCreate');
    }

    onDestroy(): void {
        hilog.info(0x3200, 'krkr', 'Ability onDestroy');
    }

    onWindowStageCreate(windowStage: window.WindowStage): void {
        hilog.info(0x3200, 'krkr', 'WindowStage onCreate');

        windowStage.loadContent('pages/Index', (err: BusinessError): void => {
            if (err.code) {
                hilog.error(0x3200, 'krkr', 'Failed to load content: %{public}d', err.code);
                return;
            }
            hilog.info(0x3200, 'krkr', 'Content loaded successfully');
        });
    }

    onWindowStageDestroy(): void {
        hilog.info(0x3200, 'krkr', 'WindowStage onDestroy');
    }
}
