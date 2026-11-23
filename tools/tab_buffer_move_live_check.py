#!/usr/bin/env python3
"""Verify Ctrl+Alt+T moves the active buffer to a workspace tab."""

import argparse
import json
from pathlib import Path
import tempfile

from fold_live_check import Mep, Xvfb


def shortcut(editor, alt=False):
    modifiers = ['Control_L', 'Alt_L'] if alt else ['Control_L']
    for key in modifiers:
        editor.rpc.call('ui.key_down', {'key': key})
    editor.rpc.call('ui.key_press', {'key': 't'})
    for key in reversed(modifiers):
        editor.rpc.call('ui.key_up', {'key': key})
    editor.pump(8)


def check(editor, root):
    original = editor.rpc.call('pane.get')
    editor.cmd('lua mep.pane_open(' + json.dumps(str(root / 'move.txt')) + ')')
    editor.cmd('lua mep.vsplit_right(' + json.dumps(str(root / 'sibling.txt')) + ')')
    sibling = editor.rpc.call('pane.get')
    editor.cmd(f"lua mep.pane_focus({original['id']}); mep.set_cursor(2,2); mep.insert_text('unsaved')")
    moved = editor.rpc.call('pane.get')
    moved_text = editor.lua_value('mep.get_line(2)')

    shortcut(editor, alt=True)
    state = editor.rpc.call('state.dump')
    assert state['active_tab'] == 1 and len(state['tabs']) == 2, state['tabs']
    assert state['tabs'][1]['root']['dir'] == 'leaf'
    pane = editor.rpc.call('pane.get')
    assert pane['buffer_id'] == moved['buffer_id'] and pane['cursor'] == moved['cursor']
    assert editor.line(2) == moved_text
    assert editor.lua_value('mep.buffer_modified(mep.current_buffer())') == 'true'

    editor.cmd('tabprevious')
    source = editor.rpc.call('state.dump')['tabs'][0]['root']
    assert [child['pane']['buffer_id'] for child in source['children']] == [
        original['buffer_id'], sibling['buffer_id'],
    ]
    editor.cmd(f"lua mep.pane_focus({sibling['id']})")
    shortcut(editor, alt=True)
    state = editor.rpc.call('state.dump')
    assert state['active_tab'] == 1 and len(state['tabs']) == 3
    assert [tab['root']['pane']['buffer_id'] for tab in state['tabs']] == [
        original['buffer_id'], sibling['buffer_id'], moved['buffer_id'],
    ]

    editor.cmd('tabprevious')
    shortcut(editor, alt=True)
    state = editor.rpc.call('state.dump')
    assert state['active_tab'] == 1 and len(state['tabs']) == 4
    assert editor.rpc.call('pane.get')['buffer_id'] == original['buffer_id']
    editor.cmd('tabprevious')
    assert editor.lua_value('mep.filename()') == ''
    assert editor.line(1) == ''
    shortcut(editor)
    state = editor.rpc.call('state.dump')
    assert state['active_tab'] == 1 and len(state['tabs']) == 5
    assert state['tabs'][2]['root']['pane']['buffer_id'] == original['buffer_id']


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build-dir', default='build/native')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='mep-tab-move-') as tmp:
        root = Path(tmp)
        for name in ('original.txt', 'move.txt', 'sibling.txt'):
            (root / name).write_text('First line\nSecond line\n')
        display = Xvfb()
        editor = None
        try:
            editor = Mep(args.build_dir, tmp, display.display, [str(root / 'original.txt')], cwd=root)
            check(editor, root)
        finally:
            if editor:
                editor.kill()
            display.close()
    print('Ctrl+Alt+T moves the active buffer, keeps unsaved edits, and preserves the other panes and tabs')


if __name__ == '__main__':
    main()
