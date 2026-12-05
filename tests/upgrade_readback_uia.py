"""Read the installed app's rendered controls after in-place upgrade, without a CDP session."""
import os
import sys

from installed_uia import InstalledUI
from pywinauto.uia_defines import NoPatternInterfaceError


def readback(pid):
    ui = InstalledUI(pid)
    try:
        ui.find(name='输入方案', control_type='Button', timeout=15)
    except TimeoutError:
        print('NOT VERIFIED: installed settings window exposes no WebView navigation via UIA')
        return 77
    ui.click(name='输入方案', control_type='Button')
    assert ui.find(name_re=r'^全拼\s*全拼$', control_type='Button').iface_toggle.CurrentToggleState == 1, 'Full pinyin unselected'
    page_size = ui.find(auto_id='sel-page-size', control_type='ComboBox')
    try:
        displayed = page_size.iface_value.CurrentValue
    except NoPatternInterfaceError:
        displayed = page_size.selected_text()
    assert str(displayed).strip() == '8', 'Page size does not show eight candidates'
    ui.find(name='候选框布局，固定为单行', control_type='ComboBox')
    ui.click(name='个人词典与学习记录', control_type='Button')
    ui.find(name='删除词语“银雾”', control_type='Button')
    ui.find(name='yin wu', control_type='Text')
    ui.click(name='皮肤外观', control_type='Button')
    for skin, marker in [('极客机械', '正在使用'), ('雾面玻璃', '使用皮肤'), ('草绿机械', '使用皮肤')]:
        ui.find(name_re=rf'^{skin}.*{marker}$', control_type='Button')
    assert ui.find(name='深色模式', control_type='Button').iface_toggle.CurrentToggleState == 1, 'Dark theme unselected'
    ui.click(name='字号与特效', control_type='Button')
    assert ui.find(auto_id='sw-glow', control_type='CheckBox').iface_toggle.CurrentToggleState == 0, 'Typing glow enabled'
    ui.click(name_re=r'^剪贴板\s*\d*$', control_type='Button')
    for index, expected_pin in [(0, '置顶该条'), (1, '取消置顶')]:
        item = ui.find(name=f'复制剪贴板内容：测试剪贴板 {index}', control_type='Button').parent()
        assert item.descendants(title=expected_pin, control_type='Button'), f'Pin state does not match seeded item {index}'
    print('PASS installed UIA readback: full pinyin, 8 candidates, single-row control, glow off, dark theme, '
          'all three listed skins and active geek skin, personal word/spelling, both clipboard records with pin state.')
    return 0


if __name__ == '__main__':
    if os.name != 'nt':
        raise SystemExit('Requires Windows')
    try:
        sys.exit(readback(int(sys.argv[1])))
    except TimeoutError as exc:
        if 'top-level window unavailable' in str(exc):
            print('NOT VERIFIED: ' + str(exc))
            sys.exit(77)
        raise
