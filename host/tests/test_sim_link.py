"""End-to-end tests of the host serial path against the simulator (no hardware)."""

import csv
import os
import time

import pytest

from tbhost import scenarios as sc
from tbhost.link import GatewayLink, Recorder
from tbhost.monitor import Dashboard, Logger
from tbhost.sim import SeqWindow, SimBench


@pytest.fixture
def bench_link():
    with SimBench(seed=11) as bench, GatewayLink(bench.port) as link:
        yield bench, link


def test_seq_window_matches_firmware_rules():
    w = SeqWindow()
    assert w.check(10) == "new"
    assert w.check(10) == "duplicate"
    assert w.check(9) == "new"  # late but inside the window
    assert w.check(11) == "new" and w.in_order == 2
    assert w.check(200) == "new"
    assert w.check(100) == "stale"


def test_request_response_and_errors(bench_link):
    _, link = bench_link
    assert link.request("PING")["ok"] is True
    status = link.request("STATUS")["data"]
    assert status["wifi_up"] is True
    bad = link.request("FAULT DROP_ACK 101")
    assert bad["ok"] is False and "usage" in bad["err"]
    assert link.request('WIFI "oops')["err"] == "unterminated quote"


def test_telemetry_and_node_command(bench_link):
    _, link = bench_link
    rec = Recorder(link)
    m = rec.wait_for(lambda m: m.get("type") == "telemetry" and m.get("state") == "LINKED", 8, mark=0)
    assert m is not None
    assert {s["name"] for s in m["samples"]} == {"temp_chip", "adc_mv", "light_lux", "ir_prox"}
    r = link.request("INJECT ir 1")
    assert r["ok"] is True and r["node_status"] == "OK"
    hit = rec.wait_for(lambda m: m.get("type") == "telemetry" and any(
        s["name"] == "ir_prox" and s["inj"] and s["v"] == 1.0 for s in m["samples"]), 4)
    assert hit is not None
    assert link.non_json_lines == 0 and link.bad_json_lines == 0


def test_logger_writes_jsonl_and_csv(bench_link, tmp_path):
    _, link = bench_link
    logger = Logger(tmp_path)
    dash = Dashboard()
    link.subscribe(logger)
    link.subscribe(dash)
    rec = Recorder(link)
    rec.wait_for(lambda m: m.get("type") == "telemetry", 8, mark=0)
    rec.wait_for(lambda m: m.get("type") == "telemetry", 3)
    logger.close()
    rows = list(csv.DictReader(logger.csv_path.open()))
    assert len(rows) >= 2 and rows[0]["state"]
    assert float(rows[-1]["adc_mv"]) > 0
    assert logger.jsonl_path.stat().st_size > 0
    assert "light_lux" in dash.render()


def test_report_files(tmp_path):
    r = sc.ScenarioResult("x", "demo", True, 1.0, [sc.Check("a", True)], {"m": 1})
    j, m = sc.write_reports([r], tmp_path, "unit")
    assert '"passed": 1' in j.read_text()
    assert "✅ PASS" in m.read_text()


@pytest.mark.skipif(not os.environ.get("TB_SLOW"), reason="full HIL suite on the simulator (~90 s): set TB_SLOW=1")
def test_full_scenario_suite_on_simulator():
    with SimBench(seed=5) as bench, GatewayLink(bench.port) as link:
        time.sleep(2)
        results = sc.run(link, sc.DEFAULT_ORDER, log=lambda s: None, seed=5)
    failed = [(r.name, [c.name for c in r.checks if not c.ok], r.error) for r in results if not r.passed]
    assert not failed
