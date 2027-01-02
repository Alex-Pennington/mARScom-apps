#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/core_channels.py (load the private channel plan into the core).

  python3 -I tests/test_core_channels.py

Every plan, designator and frequency here is made up. Each case that talks to a message core
runs the real one, never a hand-written one: a fresh core with its own folder and free
loopback ports for each such case. The service tables are the loader's own fixtures
(tests/fixtures/services), copied so that they are this user's and writable by no one else.

The core is the program GALE_REHEARSE_CORE names (mARScom-harness, branch
draft/core-services-c14, sets it for unit:core-services). No other place is searched, so an old
build is never taken silently. Without it, those cases fail: they are not skipped.
"""
import contextlib
import io
import json
import os
import shutil
import socket
import socketserver
import subprocess
import sys
import tempfile
import threading
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "tools"))

import core_channels  # noqa: E402

# Made-up frequencies. Their digit strings must never appear in any output.
F1, F2, F3, F4, F5 = 5_123_457, 6_234_568, 7_345_679, 8_456_781, 9_567_893
SECRET = [str(f) for f in (F1, F2, F3, F4, F5)] + [f"{f / 1000:.3f}" for f in (F1, F2, F3, F4, F5)] + \
         [f"{f / 1000:g}" for f in (F1, F2, F3, F4, F5)]


FIXTURES = os.path.join(HERE, "fixtures", "services")
SVC, PARK_LABEL = "test-svc", "TEST1"  # the fixture table whose receive.park_channel is TEST1


def plan(path, text):
    with open(path, "w") as f:
        f.write(text)
    return path


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def ask(port, line):
    """One request line to the core on port, and its reply line, as bytes."""
    with socket.create_connection(("127.0.0.1", port), timeout=5) as c:
        c.sendall(line)
        with c.makefile("rb") as f:
            reply = f.readline()
    if not reply.endswith(b"\n"):
        raise OSError("no reply from the core")
    return reply


class Relay(socketserver.StreamRequestHandler):
    def handle(self):
        line = self.rfile.readline()
        req = json.loads(line)
        if req["cmd"] == "channel_put":
            self.server.puts.append(req)
        self.wfile.write(ask(self.server.core_port, line))


class RealCore:
    """The real message core on loopback. `port` is a relay that passes each request and reply
    unchanged and keeps each channel_put in `puts`. The plan is read from the core itself.
    start: name -> service ("" for none), or name -> {"service", "label", "use", "ant_rx",
    "ant_tx"}: the rows the core holds at its start, written into its channel plan file (a row
    with no service cannot be put by channel_put). The core has no station controller here, so
    channels_list gives no tuner port: the ports are read from the plan file (`ports`)."""

    DEFAULT = {"service": "", "label": "", "use": "", "ant_rx": 1, "ant_tx": 1}

    def __init__(self, case, binary, tables, start=None):
        d = tempfile.TemporaryDirectory()
        case.addCleanup(d.cleanup)
        start = {n: dict(self.DEFAULT, **(v if isinstance(v, dict) else {"service": v}))
                 for n, v in (start or {}).items()}
        os.mkdir(os.path.join(d.name, "db"))
        self.plan_file = os.path.join(d.name, "db", "A.channels")
        if start:
            plan(self.plan_file, "PNA CHANNEL PLAN 1\n" + "".join(
                f"{n}|0||{r['use']}|entered by hand|{r['ant_rx']}|{r['ant_tx']}|{r['service']}|{r['label']}\n"
                for n, r in start.items()))
        self.api = free_port()
        proc = subprocess.Popen([os.path.abspath(binary), "--db-dir", os.path.join(d.name, "db"), "--station", "A",
                                 "--api-port", str(self.api), "--link", "appa", "--appa-port", str(free_port()),
                                 "--gale-dir", d.name, "--services-dir", tables, "--services-unlocked",
                                 "--controller-socket", "none"],
                                cwd=d.name, env=dict(os.environ, HOME=d.name), stdout=subprocess.DEVNULL)
        case.addCleanup(self.stop, proc)
        deadline = time.monotonic() + 20
        while True:
            case.assertIsNone(proc.poll(), "the message core ended at its start")
            try:
                ask(self.api, b'{"cmd":"status"}\n')
                break
            except OSError:
                case.assertLess(time.monotonic(), deadline, "the message core did not answer")
                time.sleep(0.05)
        relay = socketserver.TCPServer(("127.0.0.1", 0), Relay)
        relay.core_port, relay.puts = self.api, []
        self.port, self.puts = relay.server_address[1], relay.puts
        thread = threading.Thread(target=relay.serve_forever, args=(0.02,), daemon=True)
        thread.start()
        case.addCleanup(relay.server_close)
        case.addCleanup(thread.join, 5)
        case.addCleanup(relay.shutdown)
        held = self.held
        said = ("service", "label", "use")
        case.assertEqual({n: {k: held.get(n, {}).get(k) for k in said} for n in start},
                         {n: {k: r[k] for k in said} for n, r in start.items()}, "the core did not take the start rows")
        case.assertEqual(sorted(held), sorted(start))

    @staticmethod
    def stop(proc):
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()

    @property
    def held(self):
        reply = json.loads(ask(self.api, b'{"cmd":"channels_list"}\n'))
        if not reply.get("ok"):
            raise AssertionError(reply)
        return {r["name"]: r for r in reply["channels"]}

    def ports(self, name):
        """(ant_rx, ant_tx) of a row, from the core's own plan file (fields 6 and 7)."""
        with open(self.plan_file) as f:
            fields = next(line.split("|") for line in f if line.split("|")[0] == name)
        return fields[5], fields[6]

    def services(self):
        return {n: r["service"] for n, r in self.held.items()}


def run(argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rc = core_channels.main(argv, owner_uid=os.getuid())
    return rc, out.getvalue()


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def assertNoFrequency(self, text):
        for s in SECRET:
            self.assertNotIn(s, text)

    def assertLabelsOnly(self, core):
        """The core keeps labels only: no channel_put carries a frequency, a unit or a mode."""
        for p in core.puts:
            self.assertEqual(set(p) - {"cmd", "name", "label", "service", "use"}, set(), p)
            self.assertNoFrequency(json.dumps(p))


class Build(Base):
    def test_record_and_voice_labels(self):
        p = plan(os.path.join(self.d, "a.plan"),
                 "# made up\nrate 8000000\nbw_khz 7000\ndwell 2\nwwv auto 240 25\n"
                 f"record {F1}:M901 {F2}:m902\nvoice {F3}:TVX\nwindow 6000000 {F1} {F2} {F3} {F4}\n")
        t = core_channels.build([p])
        self.assertEqual(t["channels"], {"M901": F1, "M902": F2, "TVX": F3})
        self.assertEqual(t["files"], 1)

    def test_unlabelled_and_bad_labels_left_out(self):
        p = plan(os.path.join(self.d, "a.plan"),
                 f"record {F1} {F2}:7MHZ {F3}:1234 {F4}:TOOLONGDESIGNATOR {F5}:OK-1\nwindow 1 {F1}\n")
        t = core_channels.build([p])
        self.assertEqual(sorted(t["channels"]), ["OK-1"])
        self.assertEqual(t["skipped"], 3)

    def test_out_of_range_left_out(self):
        p = plan(os.path.join(self.d, "a.plan"), "record 50:LOWX 4000000000:HIGHX\n")
        t = core_channels.build([p])
        self.assertEqual(t["channels"], {})
        self.assertEqual(t["skipped"], 2)

    def test_same_designator_two_plans_within_match(self):
        a = plan(os.path.join(self.d, "a.plan"), f"record {F1}:M901\n")
        b = plan(os.path.join(self.d, "b.plan"), f"voice {F1 + 1}:M901\n")
        t = core_channels.build([a, b])
        self.assertEqual(t["channels"], {"M901": F1})
        self.assertEqual(t["refused"], [])

    def test_conflict_refused(self):
        a = plan(os.path.join(self.d, "a.plan"), f"record {F1}:M901 {F3}:M903\n")
        b = plan(os.path.join(self.d, "b.plan"), f"record {F2}:M901\n")
        t = core_channels.build([a, b])
        self.assertEqual(t["refused"], ["M901"])
        self.assertEqual(sorted(t["channels"]), ["M903"])

    def test_shared_frequency_reported(self):
        a = plan(os.path.join(self.d, "a.plan"), f"record {F1}:M901 {F1 + 20}:TVX\n")
        t = core_channels.build([a])
        self.assertEqual(t["shared"], [("M901", "TVX")])

    def test_checkerboard_json(self):
        cb = os.path.join(self.d, "checkerboard.json")
        with open(cb, "w") as f:
            json.dump({"designators": {"M901": F1, "S901": F2, "bad": "x"}, "ale_south": ["S901"], "slots": []}, f)
        t = core_channels.build([cb])
        self.assertEqual(t["channels"], {"M901": F1, "S901": F2})

    def test_directory_reads_net_plans_and_skips_backups(self):
        os.makedirs(os.path.join(self.d, "net_plans"))
        plan(os.path.join(self.d, "top.plan"), f"record {F1}:M901\n")
        plan(os.path.join(self.d, "net_plans", "n.plan"), f"record {F2}:M902\n")
        plan(os.path.join(self.d, "net_plans", "n.plan.bak-20990101"), f"record {F3}:M903\n")
        plan(os.path.join(self.d, "net_schedule.txt"), "SUN 0000 x.plan scan  # M904\n")
        t = core_channels.build([self.d])
        self.assertEqual(sorted(t["channels"]), ["M901", "M902"])
        self.assertEqual(t["files"], 2)

    def test_rows_name_no_service_by_themselves(self):
        p = plan(os.path.join(self.d, "a.plan"), f"record {F1}:M901\nvoice {F2}:TVX\n")
        t = core_channels.build([p])
        self.assertEqual(t["services"], {})
        self.assertEqual(t["unserved"], ["M901", "TVX"])
        t = core_channels.build([p], service=SVC)
        self.assertEqual(t["services"], {"M901": SVC, "TVX": SVC})
        self.assertEqual(t["unserved"], [])

    def test_chan_line_carries_its_service(self):
        """A chan line (docs/amateur-world.md) names its channel's service itself, and the
        command line's --service never replaces it."""
        p = plan(os.path.join(self.d, "hfx"),
                 f"world amateur\nrate 8000000\nwindow 6000000 {F1} {F2}\n"
                 f"chan {F1} 05XALE amateur plus auto\nchan {F2} 06XALE amateur\nchan {F3} 07XALE Both\n")
        t = core_channels.build([p], service=SVC)
        self.assertEqual(t["channels"], {"05XALE": F1, "06XALE": F2})
        self.assertEqual(t["services"], {"05XALE": "amateur", "06XALE": "amateur"})
        self.assertEqual(t["skipped"], 1, "a chan line whose service is not a service name")

    def test_plan_service_line(self):
        """A plan's own service (or, for one release, world) line is its rows' service. both
        is never a service: such a plan's rows name none."""
        a = plan(os.path.join(self.d, "a.plan"), f"service {SVC}\nrecord {F1}:M901\n")
        b = plan(os.path.join(self.d, "b.plan"), f"world amateur\nrecord {F2}:M902\n")
        c = plan(os.path.join(self.d, "c.plan"), f"world both\nrecord {F3}:M903\n")
        t = core_channels.build([a, b, c])
        self.assertEqual(t["services"], {"M901": SVC, "M902": "amateur"})
        self.assertEqual(t["unserved"], ["M903"])

    def test_a_source_that_names_no_service_does_not_contradict_one_that_does(self):
        a = plan(os.path.join(self.d, "a.plan"), f"world amateur\nrecord {F1}:M901\n")
        b = plan(os.path.join(self.d, "b.plan"), f"record {F1}:M901 {F2}:M902\n")
        c = plan(os.path.join(self.d, "c.plan"), f"service {SVC}\nworld amateur\nrecord {F3}:M903\n")
        t = core_channels.build([a, b, c], service=SVC)
        self.assertEqual(t["services"], {"M901": "amateur", "M902": SVC, "M903": SVC})
        self.assertEqual(t["two_services"], [])
        self.assertEqual(core_channels.build([c])["unserved"], ["M903"], "service and world lines that differ")

    def test_one_designator_in_two_services_refused(self):
        a = plan(os.path.join(self.d, "a.plan"), f"service {SVC}\nrecord {F1}:M901 {F2}:M902\n")
        b = plan(os.path.join(self.d, "b.plan"), f"world amateur\nrecord {F1}:M901\n")
        t = core_channels.build([a, b])
        self.assertEqual(t["two_services"], ["M901"])
        self.assertEqual(t["channels"], {"M902": F2})

    def test_unreadable_named_without_values(self):
        bad = os.path.join(self.d, "checkerboard.json")
        with open(bad, "w") as f:
            f.write("{not json")
        t = core_channels.build([bad, os.path.join(self.d, "none.plan")])
        self.assertEqual(len(t["unreadable"]), 2)
        self.assertTrue(t["unreadable"][0].startswith("checkerboard.json: "))


class WithCore(Base):
    def setUp(self):
        super().setUp()
        # The fixture tables, this user's and writable by no one else (the loader's rule).
        self.tables = os.path.join(self.d, "services")
        os.makedirs(self.tables, mode=0o755)
        os.chmod(self.tables, 0o755)
        for n in os.listdir(FIXTURES):
            shutil.copy(os.path.join(FIXTURES, n), os.path.join(self.tables, n))
            os.chmod(os.path.join(self.tables, n), 0o644)

    def real_core(self, start=None):
        binary = os.environ.get("GALE_REHEARSE_CORE")
        if not binary or not os.access(binary, os.X_OK):
            self.fail(f"no message core at {binary!r}: set GALE_REHEARSE_CORE to a built appliance-core")
        return RealCore(self, binary, self.tables, start)

    def core_run(self, core, *argv):
        return run([*argv, "--core-port", str(core.port)])


class Cli(WithCore):
    def setUp(self):
        super().setUp()
        os.makedirs(os.path.join(self.d, "net_plans"))
        plan(os.path.join(self.d, "net_plans", "a.plan"),
             f"record {F1}:M901 {F2}:M902\nvoice {F3}:TVX\nwindow 6000000 {F1} {F2} {F3} {F4}\n")

    def test_dry_run_names_only(self):
        rc, out = run([self.d, "--service", SVC])
        self.assertEqual(rc, 0)
        self.assertIn("3 designators from 1 files: M901 M902 TVX", out)
        self.assertIn(f"service {SVC}: M901 M902 TVX", out)
        self.assertNoFrequency(out)

    def test_dry_run_says_which_rows_name_no_service(self):
        rc, out = run([self.d])
        self.assertEqual(rc, 0)
        self.assertIn("3 designators from 1 files: M901 M902 TVX", out)
        self.assertIn("no service, not loaded (give --service S): M901 M902 TVX", out)

    def test_nothing_to_load(self):
        p = plan(os.path.join(self.d, "e.plan"), f"window 1 {F1}\n")
        rc, out = run([p])
        self.assertEqual(rc, 2)
        self.assertIn("nothing to load", out)

    def test_bad_service_name(self):
        for bad in ("both", "MARS", "a b", ""):
            with contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as e:
                    core_channels.main([self.d, "--service", bad])
            self.assertEqual(e.exception.code, 2, bad)

    def test_check_is_read_only(self):
        core = self.real_core({"M901": SVC})
        rc, out = self.core_run(core, self.d, "--check")
        self.assertEqual(rc, 3)
        self.assertIn("core holds 1 channels; 1 of 3 from the plan", out)
        self.assertIn("missing from the core: M902 TVX", out)
        self.assertEqual(core.puts, [])
        self.assertNoFrequency(out)

    def test_check_all_held(self):
        """The core's rows carry no mode now (labels only): a mode is never asked of it."""
        core = self.real_core({"M901": SVC, "M902": SVC, "TVX": SVC})
        rc, out = self.core_run(core, self.d, "--check")
        self.assertEqual(rc, 0, out)
        self.assertIn("missing from the core: none", out)
        self.assertNotIn("mode", out)

    def test_check_no_core(self):
        s = socket.socket()
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
        s.close()
        rc, out = run([self.d, "--check", "--core-port", str(port)])
        self.assertEqual(rc, 1)
        self.assertIn("core: message core not running on that port", out)

    def test_apply_loads_labels_and_services_only(self):
        """channel_put takes name, label, service and use, never a frequency, a mode or a port
        (the core's docs/api.md, channel_put). With no table of record row, use stays the
        core's."""
        core = self.real_core({"M901": "", "M902": {"service": "", "use": "NET", "ant_tx": 2}})
        rc, out = self.core_run(core, self.d, "--service", SVC, "--apply")
        self.assertEqual(rc, 0, out)
        self.assertEqual({p["name"] for p in core.puts}, {"M901", "M902", "TVX"})
        for p in core.puts:
            self.assertEqual(p["service"], SVC)
            self.assertEqual(p["label"], p["name"])
            self.assertNotIn("world", p)
            self.assertNotIn("use", p)  # the core keeps what it holds
            self.assertNotIn("ant_rx", p)
        self.assertLabelsOnly(core)
        self.assertEqual(core.services(), {"M901": SVC, "M902": SVC, "TVX": SVC})
        self.assertEqual((core.held["M902"]["use"], core.ports("M902")), ("NET", ("1", "2")))
        self.assertIn("channel_put: added 1, replaced 2", out)
        self.assertNotIn("ignored", out)
        self.assertNoFrequency(out)

    def test_rows_held_without_a_service_get_theirs(self):
        """A station loaded before services: every row has its frequency and USB, and no
        service, so the controller tunes none of them (a row with no service belongs to
        none). One run gives each row its service; nothing else about a row changes."""
        hfx = plan(os.path.join(self.d, "hfx"), f"world amateur\nchan {F4} 05XALE amateur plus auto\n")
        core = self.real_core({"M901": "", "M902": "", "TVX": "", "05XALE": {"service": "amateur", "label": "05XALE"}})
        rc, out = self.core_run(core, self.d, hfx, "--service", SVC, "--apply")
        self.assertEqual(rc, 0, out)
        self.assertEqual(core.services(), {"M901": SVC, "M902": SVC, "TVX": SVC, "05XALE": "amateur"})
        self.assertLabelsOnly(core)
        self.assertIn("channel_put: replaced 3, same 1", out)
        self.assertNoFrequency(out)

    # ---- a row the core already holds in another service (review of #18 stage 1 item 7, M7) ----
    def test_apply_does_not_move_a_row_the_core_holds_in_another_service(self):
        """A row's service decides its transmit rules: bands, station ID, caps, automatic
        modes. A wrong --service over a directory would re-home every row whose source names
        none, and the core answers only "replaced". Such a row is not sent, and is named."""
        core = self.real_core({"M901": "amateur", "M902": SVC})
        rc, out = self.core_run(core, self.d, "--service", SVC, "--apply")
        self.assertEqual(rc, 1, out)
        self.assertEqual(core.held["M901"]["service"], "amateur", "held as it was")
        self.assertEqual(sorted(p["name"] for p in core.puts), ["M902", "TVX"], "the other rows are loaded")
        self.assertIn("refused, service differs from what the core holds (amateur): M901", out)
        self.assertIn("--move-service", out)
        self.assertIn("channel_put: added 1, replaced 1", out)
        self.assertNotIn("service changed from what the core held", out)
        self.assertNoFrequency(out)

    def test_a_rows_own_service_does_not_move_it_either(self):
        """The same for a row whose source names its service (a chan line, a plan's service
        line): what the core holds in another service is not moved by a plan that says else."""
        plan(os.path.join(self.d, "net_plans", "b.plan"), f"service {SVC}\nrecord {F4}:M904\n")
        core = self.real_core({"M904": "amateur"})
        rc, out = self.core_run(core, os.path.join(self.d, "net_plans", "b.plan"), "--apply")
        self.assertEqual(rc, 1, out)
        self.assertEqual(core.puts, [])
        self.assertIn("refused, service differs from what the core holds (amateur): M904", out)
        self.assertIn("channel_put: nothing sent", out)

    def test_move_service_moves_the_row_and_says_so(self):
        core = self.real_core({"M901": "amateur", "M902": SVC})
        rc, out = self.core_run(core, self.d, "--service", SVC, "--apply", "--move-service")
        self.assertEqual(rc, 0, out)
        self.assertEqual(core.held["M901"]["service"], SVC)
        self.assertIn("service changed from what the core held: M901", out)
        self.assertNotIn("M902", out.split("service changed from what the core held: ")[1].splitlines()[0])
        self.assertNotIn("refused", out)
        self.assertNoFrequency(out)

    def test_move_service_is_for_apply(self):
        for argv in ([self.d, "--move-service"], [self.d, "--check", "--move-service"]):
            with contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as e:
                    core_channels.main(argv)
            self.assertEqual(e.exception.code, 2, argv)

    def test_check_exits_3_on_a_row_held_with_no_service(self):
        """The controller never tunes a row with no service (it belongs to none)."""
        core = self.real_core({"M901": "", "M902": SVC, "TVX": SVC})
        for argv in ((), ("--service", SVC)):
            rc, out = run([self.d, "--check", "--core-port", str(core.port), *argv])
            self.assertEqual(rc, 3, out)
            self.assertIn("missing from the core: none", out)
            self.assertIn("no service in the core: M901 (", out)
            self.assertNotIn("service differs", out)
        self.assertEqual(core.puts, [])

    def test_check_exits_3_on_a_row_held_in_another_service(self):
        core = self.real_core({"M901": "amateur", "M902": SVC, "TVX": SVC})
        rc, out = run([self.d, "--check", "--core-port", str(core.port), "--service", SVC])
        self.assertEqual(rc, 3, out)
        self.assertIn("service differs from what the core holds: M901 (", out)
        self.assertNotIn("no service in the core", out)
        # With no service named for the row there is nothing to compare it with.
        rc, out = run([self.d, "--check", "--core-port", str(core.port)])
        self.assertEqual(rc, 0, out)
        self.assertEqual(core.puts, [])
        self.assertNoFrequency(out)

    def test_there_is_no_mode_option(self):
        """A mode is the station controller's channel table's, never the core's."""
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as e:
                core_channels.main([self.d, "--service", SVC, "--mode", "USB"])
        self.assertEqual(e.exception.code, 2)

    def test_apply_twice_is_same(self):
        core = self.real_core()
        run([self.d, "--service", SVC, "--apply", "--core-port", str(core.port)])
        rc, out = self.core_run(core, self.d, "--service", SVC, "--apply")
        self.assertEqual(rc, 0)
        self.assertIn("channel_put: same 3", out)

    def test_apply_leaves_out_rows_that_name_no_service(self):
        plan(os.path.join(self.d, "net_plans", "b.plan"), f"service {SVC}\nrecord {F4}:M904\n")
        core = self.real_core()
        rc, out = self.core_run(core, self.d, "--apply")
        self.assertEqual(rc, 1)
        self.assertEqual([p["name"] for p in core.puts], ["M904"])
        self.assertIn("no service, not loaded (give --service S): M901 M902 TVX", out)

    def test_apply_rows_keep_their_own_service(self):
        hfx = plan(os.path.join(self.d, "hfx"), f"world amateur\nchan {F4} 05XALE amateur plus auto\n")
        core = self.real_core()
        rc, out = self.core_run(core, self.d, hfx, "--service", SVC, "--apply")
        self.assertEqual(rc, 0, out)
        self.assertEqual({p["name"]: p["service"] for p in core.puts},
                         {"M901": SVC, "M902": SVC, "TVX": SVC, "05XALE": "amateur"})
        self.assertIn("service amateur: 05XALE", out)
        self.assertNoFrequency(out)

    def test_a_name_of_the_form_freq_and_digits_is_refused_by_the_core(self):
        """The tool's is_designator takes such a name and the core's channel_put refuses it. For
        every other name here the two agree."""
        core = self.real_core()

        def put(name):
            line = json.dumps({"cmd": "channel_put", "name": name, "service": SVC}) + "\n"
            return json.loads(ask(core.api, line.encode()))

        for name in ("FREQ1", "FREQA2", "XFREQ9"):
            self.assertTrue(core_channels.is_designator(name), name)
            reply = put(name)
            self.assertFalse(reply.get("ok"), (name, reply))
            self.assertTrue(reply["error"].startswith("designator: "), (name, reply))
            self.assertNotIn(name, core.held)
        for name in ("M901", "TVX", "A5KC", "5KCX", "FREQ", "FREQ-1", "FREQUENCY", "7MHZ", "A-5KC", "901",
                     "M_1", "ABCDEFGHIJKLM"):
            reply = put(name)
            self.assertEqual(core_channels.is_designator(name), bool(reply.get("ok")), (name, reply))

    def test_apply_refusal_named(self):
        """FREQ1 passes this tool's is_designator, and the core refuses it: its text reads as a
        frequency (the core's docs/formats.md, a designator that looks like one is refused)."""
        plan(os.path.join(self.d, "net_plans", "r.plan"), f"record {F4}:FREQ1\n")
        core = self.real_core()
        rc, out = run([self.d, "--service", SVC, "--apply", "--core-port", str(core.port)])
        self.assertEqual(rc, 1, out)
        reply = json.loads(ask(core.api, (json.dumps({"cmd": "channel_put", "name": "FREQ1", "label": "FREQ1",
                                                      "service": SVC}) + "\n").encode()))
        self.assertFalse(reply.get("ok"), reply)
        self.assertIn("never a frequency", reply["error"])
        self.assertIn(f"refused by the core: FREQ1 ({reply['error']})", out)
        self.assertEqual(sorted(p["name"] for p in core.puts), ["FREQ1", "M901", "M902", "TVX"])
        self.assertEqual(sorted(core.held), ["M901", "M902", "TVX"], "the other rows are loaded")
        self.assertLabelsOnly(core)
        self.assertNoFrequency(out)

    def test_apply_service_without_a_table_is_the_cores_refusal(self):
        core = self.real_core()
        rc, out = run([self.d, "--service", "no-such", "--apply", "--core-port", str(core.port)])
        self.assertEqual(rc, 1, out)
        self.assertEqual(core.held, {})
        self.assertEqual(sorted(p["name"] for p in core.puts), ["M901", "M902", "TVX"])
        self.assertLabelsOnly(core)
        self.assertIn("refused by the core: M901 M902 TVX (refused: no table for service `no-such`)", out)

    def test_a_refusal_that_names_a_number_is_not_shown(self):
        self.assertEqual(core_channels.why_shown(f"bad frequency {F1}"), "the core's reason named a number; not shown")
        self.assertEqual(core_channels.why_shown("no table for service `x`"), "no table for service `x`")
        self.assertEqual(core_channels.why_shown(None), "no reason given")

    def test_check_and_apply_exclusive(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                core_channels.main([self.d, "--check", "--apply"])

    # ---- the park dial (docs/services.md, receive.park_channel) ---------------------------
    def park(self, text=None):
        return plan(os.path.join(self.d, "park.txt"),
                    f"# read by CAT 03 at first start\nhz = {F5}\nmode = DIG\n" if text is None else text)

    def test_park_dial_is_loaded_as_a_row_of_its_service(self):
        """The controller keys a service's message on its park channel when the radio is not
        on a channel of that service, and tunes a park only as a row of the channel table
        (docs/station-controller.md). So the dial in gale-rx's park.txt is loaded under the
        label the service's table names, in that service."""
        core = self.real_core()
        rc, out = self.core_run(core, self.d, "--service", SVC, "--park", self.park(),
                                "--services-dir", self.tables, "--apply")
        self.assertEqual(rc, 0, out)
        self.assertEqual(core.held[PARK_LABEL]["service"], SVC)
        self.assertLabelsOnly(core)
        self.assertIn(f"park: {PARK_LABEL}, a channel of service {SVC} (park.txt)", out)
        self.assertIn("4 designators from 2 files: M901 M902 TEST1 TVX", out)
        self.assertNoFrequency(out)

    def test_the_shipped_amateur_table_names_a_park_channel_the_tool_loads(self):
        """plans/services/amateur.json names one HFN channel as its park, and --park loads the dial
        under that label as a row of amateur: without it a send gets no channel unless the radio is
        already on an amateur one (docs/station-controller.md, "The channel is the controller's
        choice")."""
        with open(os.path.join(os.path.dirname(HERE), "plans", "services", "amateur.json")) as f:
            label = json.load(f)["receive"]["park_channel"]
        self.assertTrue(label)
        core = self.real_core()
        rc, out = self.core_run(core, "--service", "amateur", "--park", self.park(),
                                "--services-dir", self.tables, "--apply")
        self.assertEqual(rc, 0, out)
        self.assertEqual(core.held[label]["service"], "amateur")
        self.assertLabelsOnly(core)
        self.assertIn(f"park: {label}, a channel of service amateur (park.txt)", out)
        self.assertNoFrequency(out)

    def test_park_alone(self):
        core = self.real_core()
        rc, out = self.core_run(core, "--service", SVC, "--park", self.park(), "--services-dir", self.tables, "--apply")
        self.assertEqual(rc, 0, out)
        self.assertEqual([p["name"] for p in core.puts], [PARK_LABEL])

    def test_park_refusals_send_nothing(self):
        core = self.real_core()
        # An amateur table with no park channel (the shipped one names one): the dial is not loaded.
        none_path = os.path.join(self.tables, "amateur.json")
        with open(none_path) as f:
            t = json.load(f)
        t["receive"]["park_channel"] = None
        with open(none_path, "w") as f:
            json.dump(t, f)
        base = ["--core-port", str(core.port), "--services-dir", self.tables, "--apply", self.d]
        for argv, why in (
                (["--service", "amateur", "--park", self.park()],
                 "service amateur names no park channel (receive.park_channel): the park dial is not loaded"),
                (["--service", "no-such", "--park", self.park()], "no table for service `no-such`"),
                (["--service", SVC, "--park", self.park("mode = DIG\n")], "park.txt: no dial (hz = N, whole Hz)"),
                (["--service", SVC, "--park", self.park("hz = 12\n")], "park.txt: no dial (hz = N, whole Hz)"),
                (["--service", SVC, "--park", os.path.join(self.d, "none.txt")], "none.txt: cannot be read")):
            rc, out = run(base + argv)
            self.assertEqual(rc, 2, (argv, out))
            self.assertIn(why, out)
            self.assertIn("nothing sent", out)
            self.assertNoFrequency(out)
        self.assertEqual(core.puts, [])

    def test_park_needs_the_service_named(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as e:
                core_channels.main([self.d, "--park", self.park()])
        self.assertEqual(e.exception.code, 2)

    def test_park_table_not_this_users_is_refused(self):
        """The loader's rule: a table writable by anyone else is not read."""
        os.chmod(os.path.join(self.tables, SVC + ".json"), 0o666)
        rc, out = run([self.d, "--service", SVC, "--park", self.park(), "--services-dir", self.tables])
        self.assertEqual(rc, 2)
        self.assertIn(f"no table for service `{SVC}`", out)

    def test_park_dial_shared_with_another_row_is_said(self):
        """The controller tunes a park only when exactly one row holds its dial."""
        plan(os.path.join(self.d, "net_plans", "p.plan"), f"record {F5}:M905\n")
        rc, out = run([self.d, "--service", SVC, "--park", self.park(), "--services-dir", self.tables])
        self.assertEqual(rc, 0)
        self.assertIn(f"the park dial is also M905: the controller tunes a park only when one row holds its dial", out)
        self.assertNoFrequency(out)

    def test_park_label_held_at_another_dial_is_refused(self):
        plan(os.path.join(self.d, "net_plans", "p.plan"), f"record {F4}:{PARK_LABEL}\n")
        core = self.real_core()
        rc, out = self.core_run(core, self.d, "--service", SVC, "--park", self.park(),
                                "--services-dir", self.tables, "--apply")
        self.assertEqual(rc, 1)
        self.assertIn(f"refused, two frequencies more than 50 Hz apart: {PARK_LABEL}", out)
        self.assertIn(f"park: {PARK_LABEL} is not loaded (refused above)", out)
        self.assertNotIn(PARK_LABEL, [p["name"] for p in core.puts])
        self.assertNoFrequency(out)


class TableOfRecord(WithCore):
    """--channels-dir: the channel table of record (tools/channels.py) as the source, each row with
    its own file's service (docs/station-controller.md, "The channel table")."""

    def test_apply_from_the_channel_table(self):
        cdir = os.path.join(self.d, "channels")
        os.makedirs(cdir)
        os.chmod(cdir, 0o755)
        with open(os.path.join(os.path.dirname(HERE), "plans", "channels", "amateur.json")) as f:
            master = f.read()
        plan(os.path.join(cdir, "amateur.json"), master)
        os.chmod(os.path.join(cdir, "amateur.json"), 0o644)
        core = self.real_core()
        rc, out = run(["--channels-dir", cdir, "--apply", "--core-port", str(core.port)])
        self.assertEqual(rc, 0, out)
        self.assertEqual(sorted(core.held), ["01BALE", "03DALE", "07DALE", "10DALE", "14ALE-DATA", "14ALE-VOICE",
                                             "14BALE", "18AALE", "21BALE", "24BALE", "28BALE"])
        self.assertEqual({r["service"] for r in core.held.values()}, {"amateur"})
        self.assertEqual({r["label"] for r in core.held.values()}, set(core.held))
        self.assertLabelsOnly(core)
        self.assertNotRegex(out, r"\d{6,}")

    def test_use_from_the_table_of_record_and_never_a_port(self):
        """A row that carries use sends it. A port is never sent, even when the row carries
        one: the core takes it from the controller's table."""
        cdir = os.path.join(self.d, "channels")
        os.makedirs(cdir)
        os.chmod(cdir, 0o755)
        rows = [{"label": "M901", "dial_hz": F1, "mode": "USB", "use": "Calling", "ant_rx": 1, "ant_tx": 2},
                {"label": "M902", "dial_hz": F2, "mode": "USB"}]
        plan(os.path.join(cdir, SVC + ".json"), json.dumps({"version": 1, "service": SVC, "channels": rows}))
        os.chmod(os.path.join(cdir, SVC + ".json"), 0o644)
        core = self.real_core({"M902": {"service": SVC, "use": "NET", "ant_rx": 2}})
        rc, out = run(["--channels-dir", cdir, "--apply", "--core-port", str(core.port)])
        self.assertEqual(rc, 0, out)
        puts = {p["name"]: p for p in core.puts}
        self.assertEqual(puts["M901"]["use"], "Calling")
        self.assertFalse({"ant_rx", "ant_tx"} & (set(puts["M901"]) | set(puts["M902"])))
        self.assertNotIn("use", puts["M902"])
        self.assertEqual((core.held["M902"]["use"], core.ports("M902")), ("NET", ("2", "1")))
        self.assertLabelsOnly(core)
        self.assertNoFrequency(out)


if __name__ == "__main__":
    unittest.main()
