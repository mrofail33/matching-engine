"""End-to-end tests. Each test owns one disposable local PostgreSQL database."""
import os
from pathlib import Path
import random
import select
import subprocess
import sys
import unittest
import uuid

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "examples"))
from fix_client import Client, encode

GATEWAY = str(Path(sys.argv.pop(1)).resolve())
ASK = "11=101|54=2|38=100|40=2|44=50.00|"
BUY = "11=201|54=1|38=40|40=2|44=50.00|"


class GatewayTest(unittest.TestCase):
    def setUp(self):
        host = os.getenv("PGHOST", "")
        if not (host in ("", "127.0.0.1", "localhost", "::1") or host.startswith("/")):
            self.fail("tests require a local PostgreSQL host")
        if any(os.getenv(k) for k in ("PGSERVICE", "PGHOSTADDR")):
            self.fail("do not override the local test connection")
        name = "me_test_" + uuid.uuid4().hex
        subprocess.run(["createdb", "--maintenance-db=postgres", name], check=True)
        self.addCleanup(subprocess.run, ["dropdb", "--maintenance-db=postgres", "--force", name], check=True)
        self.env = dict(os.environ, PGDATABASE=name)
        self.start()

    def start(self):
        self.proc = subprocess.Popen([GATEWAY, "0"], stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, env=self.env, text=True)
        self.addCleanup(self.stop, self.proc)
        if not select.select([self.proc.stdout], [], [], 10)[0]:
            self.fail("startup timed out")
        line = self.proc.stdout.readline().split()
        if not line:
            self.fail(self.proc.stderr.read())
        self.assertEqual(line[:2], ["READY", "127.0.0.1"])
        self.port = int(line[2])
        return list(map(int, line[4::2]))

    @staticmethod
    def stop(proc):
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.communicate()
            raise

    def sql(self, query):
        return subprocess.check_output(["psql", "-XAt", "-v", "ON_ERROR_STOP=1", "-c", query],
                                       env=self.env, text=True).strip()

    def connect(self, seq=1, heartbeat=30):
        self.peer = Client(self.port)
        self.addCleanup(self.peer.close)
        return self.peer.logon(seq, heartbeat)

    def expect(self, kind, seq, **tags):
        reply = self.peer.receive()
        expected = {"35": kind, "34": str(seq), **tags}
        self.assertEqual({k: reply.get(k) for k in expected}, expected)
        return reply

    def test_fragmented_logon_and_pipelined_orders(self):
        self.peer = Client(self.port)
        self.addCleanup(self.peer.close)
        logon = encode(1, "A", "98=0|108=30|")
        self.peer.socket.sendall(logon[:12])
        self.peer.socket.sendall(logon[12:] + encode(2, "D", ASK) + encode(3, "D", BUY))
        self.expect("A", 1)
        self.expect("8", 2, **{"11": "101"})
        self.expect("8", 3, **{"11": "201"})
        self.expect("8", 4, **{"375": "101", "32": "40", "31": "50.00"})

    def test_graceful_logout_and_resume(self):
        self.connect()
        self.peer.send(2, "5")
        self.expect("5", 2)
        with self.assertRaises(EOFError):
            self.peer.receive()
        self.assertEqual(self.connect(3)["34"], "3")

    def test_duplicate_after_lost_ack_is_not_applied_twice(self):
        self.connect()
        self.peer.send(2, "D", ASK)
        self.peer.close()  # Intentionally do not read the first execution report.
        self.connect(3)
        self.peer.send(2, "D", ASK, duplicate=True)
        self.peer.send(4, "2", "7=2|16=2|")
        old = self.expect("8", 2, **{"11": "101", "43": "Y"})
        self.assertIn("122", old)
        self.assertEqual(self.sql("SELECT count(*) FROM me_demo.commands"), "1")

    def test_sequence_gap_resends_and_admin_gap_fill(self):
        self.connect()
        self.peer.send(3, "D", ASK)
        self.expect("2", 2, **{"7": "2", "16": "0"})
        self.assertEqual(self.sql("SELECT count(*) FROM me_demo.commands"), "0")
        self.peer.send(2, "4", "123=Y|36=3|", True)
        self.peer.send(3, "D", ASK, True)
        self.expect("8", 3)
        self.peer.send(4, "2", "7=1|16=0|")
        self.expect("4", 1, **{"36": "3", "123": "Y", "43": "Y"})
        self.expect("8", 3, **{"43": "Y"})
        self.peer.send(5, "1", "112=test|")
        self.expect("0", 4, **{"112": "test"})

    def test_restart_restores_fifo_after_replace_and_partial_fill(self):
        self.connect()
        self.peer.send(2, "D", ASK)
        self.peer.send(3, "D", ASK.replace("101", "102"))
        self.peer.send(4, "G", "11=103|41=101|54=2|38=75|40=2|44=50.00|")
        self.peer.send(5, "D", BUY)
        for seq in range(2, 6):
            self.expect("8", seq)
        self.expect("8", 6, **{"375": "103", "32": "40"})
        self.proc.kill()
        self.proc.wait(timeout=5)
        self.assertEqual(self.start(), [6, 7, 2])
        self.connect(6)
        self.peer.send(7, "D", BUY.replace("201", "202"))
        self.expect("8", 8)
        self.expect("8", 9, **{"375": "103", "32": "35"})
        self.expect("8", 10, **{"375": "102", "32": "5"})
        self.peer.send(8, "F", "11=301|41=102|")
        self.expect("8", 11, **{"150": "4", "38": "95"})
        self.peer.send(9, "2", "7=6|16=8|")
        self.expect("8", 6, **{"43": "Y", "32": "40"})
        self.expect("4", 7, **{"36": "8"})
        self.expect("8", 8, **{"43": "Y"})
        self.proc.kill()
        self.proc.wait(timeout=5)
        self.assertEqual(self.start(), [10, 12, 0])

    def test_rejects_wrong_logon_sequence_and_stale_message(self):
        with self.assertRaisesRegex(ValueError, "Expected MsgSeqNum 1"):
            self.connect(4)
        self.connect()
        self.peer.send(1, "D", ASK)
        self.expect("5", 3, **{"58": "sequence too low"})
        self.assertEqual(self.sql("SELECT count(*) FROM me_demo.commands"), "0")

    def test_malformed_order_does_not_mutate_book(self):
        self.connect()
        for i, fields in enumerate((ASK + "59=6|", ASK.replace("38=100", "38=-1")), start=2):
            self.peer.send(i, "D", fields)
            self.expect("3", i, **{"45": str(i)})
        self.peer.send(4, "D", ASK)
        self.expect("8", 4, **{"150": "0"})
        self.assertEqual(self.sql("SELECT count(*) FROM me_demo.commands"), "1")

    def test_checksum_failure_and_prelogon_order(self):
        for bad in (encode(1, "D", ASK), encode(1, "A", "98=0|108=30|").replace(b"108=30", b"108=31")):
            peer = Client(self.port)
            self.addCleanup(peer.close)
            peer.socket.sendall(bad)
            with self.assertRaises(EOFError):
                peer.receive()
        self.assertEqual(self.connect()["34"], "1")

    def test_failed_commit_rolls_back_before_acknowledging(self):
        self.connect()
        self.peer.send(2, "D", ASK)
        self.expect("8", 2)
        self.sql("ALTER TABLE me_demo.outbox ADD CONSTRAINT test_fail CHECK(seq <> 4)")
        self.peer.send(3, "D", BUY)  # Two reports. The second insert fails.
        with self.assertRaises(EOFError):
            self.peer.receive()
        self.assertEqual(self.proc.wait(timeout=5), 1)
        self.assertEqual(self.sql("SELECT next_in,next_out,commands,reports FROM me_demo.session_state"), "3|3|1|1")
        self.sql("ALTER TABLE me_demo.outbox DROP CONSTRAINT test_fail")
        self.assertEqual(self.start(), [3, 3, 1])
        self.connect(3)
        self.peer.send(4, "F", "11=999|41=101|")
        self.expect("8", 4, **{"38": "100"})

    def test_exclusive_writer(self):
        other = subprocess.run([GATEWAY, "0"], env=self.env, capture_output=True, timeout=5, text=True)
        self.assertEqual(other.returncode, 1)
        self.assertIn("another gateway", other.stderr)

    def test_corrupt_outbox_stops_startup(self):
        self.connect()
        self.peer.send(2, "D", ASK)
        self.expect("8", 2)
        self.stop(self.proc)
        self.sql("UPDATE me_demo.outbox SET body='bad'")
        other = subprocess.run([GATEWAY, "0"], env=self.env, capture_output=True, timeout=5, text=True)
        self.assertEqual(other.returncode, 1)
        self.assertIn("inconsistent journal", other.stderr)

    def test_wrong_symbol_and_side_leave_order_unchanged(self):
        self.connect()
        self.peer.send(2, "D", ASK + "55=OTHER|")
        self.expect("3", 2, **{"58": "unknown symbol"})
        self.peer.send(3, "D", ASK + "55=DEMO|")
        self.expect("8", 3)
        self.peer.send(4, "G", "11=102|41=101|54=1|38=75|40=2|44=50.00|")
        self.expect("3", 4, **{"58": "side mismatch"})
        self.peer.send(5, "F", "11=303|41=101|54=2|")
        self.expect("8", 5, **{"38": "100"})

    def test_random_stream_matches_uninterrupted_cli_across_four_restarts(self):
        # Compare every report, removing only fields added by the transport.
        rng = random.Random(481)
        orders = []
        for i in range(1, 1001):
            qty, side, price = rng.randint(1, 80), rng.choice("12"), rng.randint(48, 52)
            if i % 7 == 0:
                orders.append(("F", f"11={i}|41={rng.randrange(1, i)}|"))
            elif i % 11 == 0:
                orders.append(("G", f"11={i}|41={rng.randrange(1, i)}|38={qty}|40=2|44={price}|"))
            else:
                tif = rng.choice(["", "", "", "59=3|", "59=4|"])
                orders.append(("D", f"11={i}|54={side}|38={qty}|40=2|44={price}|{tif}"))
        raw = "".join(f"35={kind}|{fields}\n" for kind, fields in orders)
        result = subprocess.run([Path(GATEWAY).with_name("matching_engine")], text=True,
                                input=raw, capture_output=True, timeout=10, check=True)

        def normalize(fields):
            return {k: v for k, v in fields.items() if k not in {"8", "9", "10", "34", "49", "56", "52"}}

        expected = [normalize(dict(f.split("=", 1) for f in line.rstrip("|").split("|")))
                    for line in result.stdout.splitlines()]
        actual = []
        incoming = outgoing = 1
        for batch in range(5):
            if batch:
                self.proc.kill()
                self.proc.wait(timeout=5)
                self.assertEqual(self.start()[:2], [incoming, outgoing])
            self.assertEqual(self.connect(incoming)["34"], str(outgoing))
            incoming += 1
            outgoing += 1
            for kind, fields in orders[batch * 200:(batch + 1) * 200]:
                self.peer.send(incoming, kind, fields)
                incoming += 1
            self.peer.send(incoming, "1", "112=flush|")
            incoming += 1
            while True:
                response = self.peer.receive()
                self.assertEqual(response["34"], str(outgoing))
                outgoing += 1
                if response["35"] == "0" and response.get("112") == "flush":
                    break
                self.assertEqual(response["35"], "8")
                actual.append(normalize(response))
        self.assertEqual(actual, expected)
        self.assertEqual(self.sql("SELECT count(*) FROM me_demo.commands"), "1000")
        print(f"Compared {len(actual)} reports across four restarts", flush=True)

    def test_idle_peer_must_answer_test_request(self):
        self.connect(heartbeat=1)
        self.expect("0", 2)
        probe = self.expect("1", 3)
        self.peer.send(2, "0", f"112={probe['112']}|")
        self.peer.send(3, "1", "112=ready|")
        self.expect("0", 4, **{"112": "ready"})
        self.expect("0", 5)
        self.expect("1", 6)
        self.expect("5", 7, **{"58": "heartbeat timeout"})


if __name__ == "__main__":
    unittest.main(verbosity=2)
