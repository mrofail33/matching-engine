"""Small FIX 4.2 demo peer. Run against a fresh local gateway only."""
import argparse
import datetime
import socket

SOH = b"\x01"


def encode(seq, kind, fields="", duplicate=False):
    timestamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%d-%H:%M:%S")
    header = f"35={kind}|49=CLIENT|56=ENGINE|34={seq}|"
    if duplicate:
        header += f"43=Y|52={timestamp}|122={timestamp}|"
    else:
        header += f"52={timestamp}|"
    body = (header + fields).encode("ascii").replace(b"|", SOH)
    partial = b"8=FIX.4.2" + SOH + b"9=" + str(len(body)).encode() + SOH + body
    return partial + f"10={sum(partial) % 256:03d}".encode() + SOH


class Client:
    def __init__(self, port):
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=5)
        self.pending = b""

    def close(self):
        self.socket.close()

    def send(self, seq, kind, fields="", duplicate=False):
        self.socket.sendall(encode(seq, kind, fields, duplicate))

    def _read(self):
        data = self.socket.recv(4096)
        if not data:
            raise EOFError("gateway disconnected")
        self.pending += data

    def receive(self):
        while self.pending.count(SOH) < 2:
            self._read()
        start, length, _ = self.pending.split(SOH, 2)
        if start != b"8=FIX.4.2" or not length.startswith(b"9="):
            raise ValueError("invalid header")
        size = len(start) + len(length) + 2 + int(length[2:])
        if size > 17000:
            raise ValueError("reply too large")
        while len(self.pending) < size + 7:
            self._read()
        data, check = self.pending[:size], self.pending[size:size+7]
        self.pending = self.pending[size+7:]
        if check != f"10={sum(data) % 256:03d}".encode() + SOH:
            raise ValueError("length or checksum mismatch")
        fields = dict(item.split("=", 1) for item in data[:-1].decode("ascii").split("\x01"))
        if fields["49"] != "ENGINE" or fields["56"] != "CLIENT":
            raise ValueError("wrong session")
        return fields

    def logon(self, seq, interval=30):
        self.send(seq, "A", f"98=0|108={interval}|")
        response = self.receive()
        if response["35"] != "A":
            raise ValueError(response.get("58", "logon failed"))
        return response


def demo(port):
    first = Client(port)
    try:
        first.logon(1)
        first.send(2, "D", "11=101|54=2|38=100|40=2|44=50.00|")
        print("Resting sell", first.receive())
    finally:
        first.close()
    second = Client(port)
    try:
        second.logon(3)
        second.send(4, "2", "7=2|16=2|")
        print("Replayed report", second.receive())
        second.send(5, "D", "11=102|54=1|38=40|40=2|44=50.00|")
        print("New buy", second.receive())
        print("Partial fill", second.receive())
        second.send(6, "F", "11=103|41=101|")
        print("Cancelled balance", second.receive())
        second.send(7, "5")
        print("Logout", second.receive())
    finally:
        second.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", type=int)
    demo(parser.parse_args().port)
