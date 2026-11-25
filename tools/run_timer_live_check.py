#!/usr/bin/env python3
"""Drive a real mep and check the terminal's run timer end to end.

mep-term-run-timer-test covers the state machine against made-up samples.
What it cannot cover is where the samples come from: a real shell in a real
PTY, handing the terminal's foreground to the job Run typed into it and
taking it back afterwards. So this runs files through the Run button in a
throwaway mep and asserts on what mep.terminal_info reports: counting while
the program runs, the total once it ends, and one total -- not two -- for a
`first && second` line, where the shell holds the foreground for an instant
between the jobs.

Usage: tools/run_timer_live_check.py [--build-dir build/native] [--keep] [--shot PATH]
"""

import argparse
import os
import shutil
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fold_live_check import Mep, Xvfb  # noqa: E402

INFO = ("(function() local e = mep.tab_terminals[mep.current_tab_id()] "
        "if not e then return 'none' end "
        "local i = mep.terminal_info(e.buf) "
        "if not i then return 'none' end "
        "return tostring(i.run_state) .. ' ' .. tostring(i.run_seconds) end)()")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build-dir', default='build/native')
    parser.add_argument('--keep', action='store_true')
    parser.add_argument('--shot', help='save a screenshot taken mid-run here')
    args = parser.parse_args()
    python = shutil.which('python3')
    if not python:
        parser.error('python3 must be on PATH')
    home = tempfile.mkdtemp(prefix='meprt-')
    xv = Xvfb()
    editor = None
    try:
        work = Path(home) / 'w'
        work.mkdir()
        slow = work / 'slow.py'
        slow.write_text('import time\nprint("start", flush=True)\ntime.sleep(2)\nprint("end")\n')
        two = work / 'two.py'
        two.write_text('# CMD: sleep 0.5 && sleep 1.5\n')
        editor = Mep(args.build_dir, home, xv.display, [str(slow)], cwd=str(work))

        def info():
            value = editor.lua_value(INFO)
            if value is None or value.startswith('ERR'):
                raise RuntimeError('terminal_info: %r\n%s' % (value, editor.log_tail()))
            state, _, seconds = value.partition(' ')
            return state, (None if seconds in ('nil', '') else float(seconds))

        def run_and_time(label, shot=None):
            """Run the current file; return (live readings, total)."""
            editor.cmd('lua mep.run_button_run()')
            live = []
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                state, seconds = info()
                if state == 'running':
                    live.append(seconds)
                    if shot and len(live) == 4:
                        editor.screenshot(shot)
                elif state == 'done' and live:
                    return live, seconds
                editor.pump(2)
            raise AssertionError(label + ': the run never finished; last=' + str(info()) + '\n' + editor.log_tail())

        assert info()[0] in ('none', 'nil'), info()

        # A fresh terminal: the command is queued past the shell's startup.
        live, total = run_and_time('python', args.shot)
        assert len(live) >= 3 and live == sorted(live) and live[-1] > live[0], live
        print('PASS: the timer counts up while the program runs (%d readings, %.1fs .. %.1fs)'
              % (len(live), live[0], live[-1]))
        assert total is not None and 1.9 <= total <= 3.5, total
        print('PASS: a 2s program reports %.2fs once it ends' % total)
        assert info() == ('done', total), info()
        print('PASS: the total stays put afterwards')

        # The same, now-open terminal; a two-job line.
        editor.cmd('e ' + str(two))
        live, total = run_and_time('two jobs')
        assert total is not None and 1.9 <= total <= 3.2, total
        print('PASS: `sleep 0.5 && sleep 1.5` is timed as one run (%.2fs), not ended between the jobs' % total)

        editor.cmd('lua mep.terminal_run_timer(mep.tab_terminals[mep.current_tab_id()].buf, false)')
        assert info()[0] == 'nil', info()
        print('PASS: the readout can be cleared')

        editor.cmd('lua mep.opt.run_timer = false')
        editor.cmd('lua mep.run_button_run()')
        editor.pump(20)
        assert info()[0] == 'nil', info()
        print('PASS: mep.opt.run_timer = false turns it off')
    finally:
        if editor:
            editor.kill()
        xv.close()
        if args.keep:
            print('Kept isolated editor home:', home)
        else:
            shutil.rmtree(home, ignore_errors=True)


if __name__ == '__main__':
    main()
