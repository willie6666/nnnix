#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/nnshare.py's start and undo paths with every system command replaced
(run by `make host-test`; nothing on this computer is changed): --dry-run
changes nothing for `on` or `run`, and an undo that fails keeps the state file
so that `off` can try again and `on` does not start over it."""
import subprocess
import sys
import tempfile
import threading
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
import nnshare                                                # noqa: E402

checks = failures = 0


def check(ok, what):
    global checks, failures
    checks += 1
    if not ok:
        failures += 1
        print(f'test_nnshare: FAILED: {what}', file=sys.stderr)


tmp = Path(tempfile.mkdtemp())
nnshare.STATE, nnshare.LOCK, nnshare.LOG = tmp / 'state.json', tmp / 'lock', tmp / 'log'
calls = []
fail_on = set()


def sh(*cmd, input=None, check=True):
    calls.append(cmd)
    bad = any(' '.join(cmd).startswith(f) for f in fail_on)
    return SimpleNamespace(returncode=1 if bad else 0, stdout='', stderr='injected failure' if bad else '')


PLAN = {'iface': 'eth9', 'uplinks': ['eth0'], 'add_address': True, 'was_up': True, 'enable_forwarding': False}
nnshare.sh = sh
nnshare.plan = lambda iface: dict(PLAN)
nnshare.resolver = lambda: '127.0.0.53'
real_serve = nnshare.serve
nnshare.serve = lambda p, ready, stop: calls.append(('serve',))
nnshare.print = lambda *a, **k: None                          # quiet
nnshare.log = lambda msg: None


def args(dry_run):
    return SimpleNamespace(iface='eth9', dry_run=dry_run, token='')


for foreground in (False, True):
    calls.clear()
    rc = nnshare.start(args(True), foreground)
    check(rc == 0 and not calls and not nnshare.STATE.exists(),
          f'{"run" if foreground else "on"} --dry-run changes nothing: {calls}')
try:
    nnshare.run_server(args(True))
    check(False, 'run_server refuses --dry-run')
except RuntimeError:
    check(True, 'run_server refuses --dry-run')

# An undo that fails keeps the record, with what failed.
state = dict(PLAN, pid=1, start=1, token='x', serving=True)
nnshare.save_state(state)
fail_on = {'ip addr del'}
failed = nnshare.tidy(state)
kept = nnshare.load_state()
check(failed and kept and kept.get('undo_failed') == failed and not kept['serving'],
      f'a failed undo keeps the state file: {failed} {kept}')
calls.clear()
rc = nnshare.start(args(False), False)
check(rc == 1 and not any(c[0] == sys.executable for c in calls) and nnshare.STATE.exists(),
      'on does not start over a record it could not undo')
fail_on = set()
failed = nnshare.tidy(nnshare.load_state())
check(not failed and not nnshare.STATE.exists(), 'once the undo works, the record goes')

# Undone before (an address already gone, a table already deleted): not a failure.
real_sh = sh


def gone(*cmd, input=None, check=True):
    calls.append(cmd)
    msg = {'ip': 'RTNETLINK answers: Cannot assign requested address', 'nft': 'Error: No such file or directory'}
    return SimpleNamespace(returncode=2, stdout='', stderr=msg.get(cmd[0], 'other'))


nnshare.sh = gone
check(nnshare.undo(PLAN) == [], 'an undo of what is already undone succeeds')
nnshare.sh = real_sh

# An existing address is independent of the interface's administrative state.
calls.clear()
for added in (True, False):
    for was_up in (True, False):
        calls.clear()
        plan = dict(PLAN, add_address=added, was_up=was_up)
        nnshare.apply(plan, False)
        nnshare.undo(plan)
        check((('ip', 'link', 'set', 'eth9', 'down') in calls) == (not was_up), 'restore link state')
        check(any(c[:3] == ('ip', 'addr', 'del') for c in calls) == added, 'remove only our address')

# A timed-out stop must not wait forever on the lock or touch live settings.
with patch.object(nnshare, 'load_state', return_value=state), \
     patch.object(nnshare, 'is_server', return_value=True), \
     patch.object(nnshare.os, 'pidfd_open', return_value=99, create=True), \
     patch.object(nnshare.os, 'close') as close, \
     patch.object(nnshare.signal, 'pidfd_send_signal', create=True) as kill, \
     patch.object(nnshare.select, 'select', return_value=([], [], [])), \
     patch.object(nnshare, 'take_lock') as lock, patch.object(nnshare, 'tidy') as tidy:
    check(nnshare.stop_sharing() == 1, 'off reports timeout instead of hanging')
    check(kill.call_count == 1 and close.call_count == 1, 'off signals and closes PID fd')
    check(not lock.called and not tidy.called, 'timeout leaves live server cleanup alone')

with patch.object(nnshare, 'load_state', side_effect=[state, dict(state, token='new')]), \
     patch.object(nnshare, 'is_server', return_value=False), \
     patch.object(nnshare, 'server_running', return_value=False), \
     patch.object(nnshare, 'take_lock', return_value=99) as lock, \
     patch.object(nnshare.os, 'close'), patch.object(nnshare, 'tidy') as tidy:
    check(nnshare.stop_sharing() == 1, 'off does not act on a replacement server')
    check(lock.call_args.args == () and not tidy.called, 'lock is nonblocking and replacement is not cleaned')

# Deadline expiry requests cancellation; it never force-kills the child,
# even if its cleanup outlasts the bounded wait.
for slow in (False, True):
    child = Mock(pid=123, **{'poll.return_value': None})
    if slow:
        child.wait.side_effect = subprocess.TimeoutExpired('nnshare', nnshare.STOP_TIMEOUT)
    with patch.object(nnshare.subprocess, 'Popen', return_value=child), \
         patch.object(nnshare.time, 'monotonic', side_effect=[0, nnshare.START_TIMEOUT]):
        check(nnshare.start(args(False), False) == 1, 'on reports timed-out startup')
    check(child.terminate.call_count == 1 and not child.kill.called, 'startup timeout requests cooperative stop')
    check(child.wait.call_args.kwargs == {'timeout': nnshare.STOP_TIMEOUT}, 'startup timeout bounds the cleanup wait')


# The SIGTERM handler is in place before the first network mutation, and
# stopping during apply runs rollback instead of starting the sockets.
handlers = {}
def signals(which, handle):
    old = handlers.get(which)
    handlers[which] = handle
    return old


def interrupted(*cmd, input=None, check=True):
    if cmd[:3] == ('ip', 'addr', 'add'):
        handlers[nnshare.signal.SIGTERM]()
    return real_sh(*cmd, input=input, check=check)


calls.clear()
with patch.object(nnshare.signal, 'signal', side_effect=signals), patch.object(nnshare, 'sh', new=interrupted):
    check(nnshare.run_server(args(False)) == 1, 'cancelled apply reports startup failure')
check(any(c[:3] == ('ip', 'addr', 'del') for c in calls), 'cancelled apply rolls back the address')
check(('serve',) not in calls and not any(c[:3] == ('ip', 'link', 'set') for c in calls)
      and not nnshare.STATE.exists(), 'cancelled apply stops before later mutations and readiness')


# A service must explicitly report binding. Merely starting the worker or
# having one of the two sockets ready is not enough.
markers = []
stop = threading.Event()
def fake_dhcp(_iface, stop, ready):
    markers.append('dhcp bound')
    ready.set()
    stop.wait(1)


def fake_dns(stop, _counts, ready):
    markers.append('dns bound')
    ready.set()
    stop.wait(1)


def announce():
    markers.append('ready')
    stop.set()


with patch.object(nnshare, 'dhcp_server', new=fake_dhcp), patch.object(nnshare, 'dns_relay', new=fake_dns):
    real_serve(PLAN, announce, stop)
check(set(markers[:2]) == {'dhcp bound', 'dns bound'} and markers[2:] == ['ready'],
      'sharing is announced only after both sockets bind')


def failed_dns(*_args):
    raise RuntimeError('mock bind failed')


markers.clear()
stop.clear()
with patch.object(nnshare, 'dhcp_server', new=fake_dhcp), patch.object(nnshare, 'dns_relay', new=failed_dns):
    try:
        real_serve(PLAN, announce, stop)
        check(False, 'bind failure is reported')
    except RuntimeError as err:
        check('mock bind failed' in str(err) and 'ready' not in markers and stop.is_set(),
              'bind failure stops sibling and never announces readiness')

print(f'test_nnshare: {checks} checks, {failures} failed')
sys.exit(1 if failures else 0)
