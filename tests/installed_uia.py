"""UI Automation for the installed settings WebView in a disposable Windows CI user session."""
import os
import re
import time

from pywinauto import Desktop
from pywinauto.base_wrapper import ElementNotVisible
from pywinauto.uia_defines import NoPatternInterfaceError


class InstalledUI:
    def __init__(self, pid, timeout=20):
        if os.environ.get('GITHUB_ACTIONS') != 'true' or os.environ.get('RUNNER_ENVIRONMENT') != 'github-hosted':
            raise RuntimeError('Only the disposable installed-client acceptance profile may be automated')
        desktop = Desktop(backend='uia')
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            candidates = desktop.windows(process=pid, title='方寸输入法', visible_only=True)
            if len(candidates) == 1:
                self.window = candidates[0]
                break
            time.sleep(.35)
        else:
            raise TimeoutError('Installed settings top-level window unavailable on this Windows desktop')
        # Invoking UIA patterns also works when Windows denies changing the foreground.
        try:
            self.window.maximize()
            self.window.set_focus()
        except (RuntimeError, OSError, ElementNotVisible):
            pass

    def find(self, name=None, auto_id=None, control_type=None, name_re=None, timeout=8):
        filters = {k: v for k, v in [('control_type', control_type), ('title', name)] if v is not None}
        deadline = time.monotonic() + timeout
        pattern = re.compile(name_re) if name_re is not None else None
        while True:
            elements = self.window.descendants(**filters)
            if auto_id is not None:
                elements = [e for e in elements if e.element_info.automation_id == auto_id]
            if pattern:
                elements = [e for e in elements if pattern.search(e.element_info.name)]
            if len(elements) == 1:
                return elements[0]
            if time.monotonic() >= deadline:
                raise TimeoutError(f'Installed window has {len(elements)} matches for {filters}, id={auto_id!r}, regex={name_re!r}')
            time.sleep(.25)

    def click(self, **selectors):
        control = self.find(**selectors)
        # Some nodes (e.g. HTML summary or tabs) expose different patterns in WebView2.
        for pattern, action in [('iface_invoke', 'Invoke'), ('iface_selection_item', 'Select'),
                                ('iface_expand_collapse', 'Expand'), ('iface_toggle', 'Toggle')]:
            try:
                getattr(getattr(control, pattern), action)()
                return
            except (NoPatternInterfaceError, AttributeError):
                continue
        try:
            control.iface_scroll_item.ScrollIntoView()
        except (NoPatternInterfaceError, AttributeError):
            pass
        control.click_input()

    def set_value(self, text, **selectors):
        # Do not log the synthetic token or alter the test's system clipboard.
        self.find(**selectors).iface_value.SetValue(text)
