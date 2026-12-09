#!/usr/bin/env python3
"""Controlled pure-Python RFC 7540 / RFC 7541 HTTP/2 TLS test server.

Port 18452: h2-only (ALPN ["h2"], refuses non-h2 ALPN and HTTP/1.x).
Port 18453: dual-ALPN (ALPN ["h2", "http/1.1"], speaks h2 or HTTP/1.1 per negotiation).
"""
import gzip
import json
from pathlib import Path
import socket
import ssl
import struct
import sys
import threading
import time
import zlib

STATIC_TABLE = [
    (b":authority", b""), (b":method", b"GET"), (b":method", b"POST"),
    (b":path", b"/"), (b":path", b"/index.html"), (b":scheme", b"http"),
    (b":scheme", b"https"), (b":status", b"200"), (b":status", b"204"),
    (b":status", b"206"), (b":status", b"304"), (b":status", b"400"),
    (b":status", b"404"), (b":status", b"500"), (b"accept-charset", b""),
    (b"accept-encoding", b"gzip, deflate"), (b"accept-language", b""),
    (b"accept-ranges", b""), (b"accept", b""), (b"access-control-allow-origin", b""),
    (b"age", b""), (b"allow", b""), (b"authorization", b""), (b"cache-control", b""),
    (b"content-disposition", b""), (b"content-encoding", b""), (b"content-language", b""),
    (b"content-length", b""), (b"content-location", b""), (b"content-range", b""),
    (b"content-type", b""), (b"cookie", b""), (b"date", b""), (b"etag", b""),
    (b"expect", b""), (b"expires", b""), (b"from", b""), (b"host", b""),
    (b"if-match", b""), (b"if-modified-since", b""), (b"if-none-match", b""),
    (b"if-range", b""), (b"if-unmodified-since", b""), (b"last-modified", b""),
    (b"link", b""), (b"location", b""), (b"max-forwards", b""),
    (b"proxy-authenticate", b""), (b"proxy-authorization", b""), (b"range", b""),
    (b"referer", b""), (b"refresh", b""), (b"retry-after", b""), (b"server", b""),
    (b"set-cookie", b""), (b"strict-transport-security", b""),
    (b"transfer-encoding", b""), (b"user-agent", b""), (b"vary", b""),
    (b"via", b""), (b"www-authenticate", b""),
]

HUFF_BITS = [
    13, 23, 28, 28, 28, 28, 28, 28, 28, 24, 30, 28, 28, 30, 28, 28,
    28, 28, 28, 28, 28, 28, 30, 28, 28, 28, 28, 28, 28, 28, 28, 28,
    6, 10, 10, 12, 13, 6, 8, 11, 10, 10, 8, 11, 8, 6, 6, 6,
    5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 7, 8, 15, 6, 12, 10,
    13, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 8, 7, 8, 13, 19, 13, 14, 6,
    15, 5, 6, 5, 6, 5, 6, 6, 6, 5, 7, 7, 6, 6, 6, 5,
    6, 7, 6, 5, 5, 6, 7, 7, 7, 7, 7, 15, 11, 14, 13, 28,
    20, 22, 20, 20, 22, 22, 22, 23, 22, 23, 23, 23, 23, 23, 24, 23,
    24, 24, 22, 23, 24, 23, 23, 23, 23, 21, 22, 23, 22, 23, 23, 24,
    22, 21, 20, 22, 22, 23, 23, 21, 23, 22, 22, 24, 21, 22, 23, 23,
    21, 21, 22, 21, 23, 22, 23, 23, 20, 22, 22, 22, 23, 22, 22, 23,
    26, 26, 20, 19, 22, 23, 22, 25, 26, 26, 26, 27, 27, 26, 24, 25,
    19, 21, 26, 27, 27, 26, 27, 24,
    21, 21, 26, 26, 28, 27, 27, 27,
    20, 24, 20, 21, 22, 21, 21, 23,
    22, 22, 25, 25, 24, 24, 26, 23,
    26, 27, 26, 26, 27, 27, 27, 27,
    27, 28, 27, 27, 27, 27, 27, 26,
    30,
]

HUFF_CODES = [0] * 257
_order = sorted(range(257), key=lambda s: (HUFF_BITS[s], s))
_code = 0
_prev = 0
HUFF_DEC = {}
for _s in _order:
    _b = HUFF_BITS[_s]
    _code <<= (_b - _prev)
    HUFF_CODES[_s] = _code
    HUFF_DEC[(_b, _code)] = _s
    _code += 1
    _prev = _b


def huff_encode(data: bytes) -> bytes:
    acc = 0
    nbits = 0
    out = bytearray()
    for ch in data:
        b = HUFF_BITS[ch]
        acc = (acc << b) | HUFF_CODES[ch]
        nbits += b
        while nbits >= 8:
            nbits -= 8
            out.append((acc >> nbits) & 0xFF)
    if nbits > 0:
        out.append(((acc << (8 - nbits)) | ((1 << (8 - nbits)) - 1)) & 0xFF)
    return bytes(out)


def huff_decode(data: bytes) -> bytes:
    out = bytearray()
    acc = 0
    nbits = 0
    for byte in data:
        for shift in range(7, -1, -1):
            acc = (acc << 1) | ((byte >> shift) & 1)
            nbits += 1
            sym = HUFF_DEC.get((nbits, acc))
            if sym is not None:
                if sym == 256:
                    raise ValueError("EOS in huffman")
                out.append(sym)
                acc = 0
                nbits = 0
    return bytes(out)


def enc_int(mask: int, pbits: int, val: int) -> bytes:
    mp = (1 << pbits) - 1
    if val < mp:
        return bytes([mask | val])
    out = bytearray([mask | mp])
    val -= mp
    while val >= 128:
        out.append((val & 0x7F) | 0x80)
        val >>= 7
    out.append(val)
    return bytes(out)


def enc_str(val: bytes, huffman: bool = False) -> bytes:
    if huffman:
        enc = huff_encode(val)
        return enc_int(0x80, 7, len(enc)) + enc
    return enc_int(0x00, 7, len(val)) + val


def dec_int(buf: bytes, pos: int, pbits: int):
    mp = (1 << pbits) - 1
    val = buf[pos] & mp
    pos += 1
    if val < mp:
        return val, pos
    shift = 0
    while True:
        b = buf[pos]
        pos += 1
        val += (b & 0x7F) << shift
        if not (b & 0x80):
            return val, pos
        shift += 7


def dec_str(buf: bytes, pos: int):
    huff = (buf[pos] & 0x80) != 0
    slen, pos = dec_int(buf, pos, 7)
    raw = buf[pos:pos + slen]
    pos += slen
    return (huff_decode(raw) if huff else raw), pos


class HpackTable:
    def __init__(self, max_size=4096):
        self.entries = []
        self.size = 0
        self.max_size = max_size

    def insert(self, name: bytes, val: bytes):
        esize = len(name) + len(val) + 32
        while self.entries and self.size + esize > self.max_size:
            n, v = self.entries.pop()
            self.size -= len(n) + len(v) + 32
        if esize <= self.max_size:
            self.entries.insert(0, (name, val))
            self.size += esize

    def lookup(self, idx: int):
        if 1 <= idx <= 61:
            return STATIC_TABLE[idx - 1]
        return self.entries[idx - 62]

    def decode(self, block: bytes):
        pos = 0
        out = []
        while pos < len(block):
            b = block[pos]
            if b & 0x80:
                idx, pos = dec_int(block, pos, 7)
                out.append(self.lookup(idx))
            elif (b & 0xE0) == 0x20:
                self.max_size, pos = dec_int(block, pos, 5)
                while self.entries and self.size > self.max_size:
                    n, v = self.entries.pop()
                    self.size -= len(n) + len(v) + 32
            else:
                index_it = (b & 0x40) != 0
                pbits = 6 if index_it else 4
                idx, pos = dec_int(block, pos, pbits)
                if idx:
                    name = self.lookup(idx)[0]
                else:
                    name, pos = dec_str(block, pos)
                val, pos = dec_str(block, pos)
                if index_it:
                    self.insert(name, val)
                out.append((name, val))
        return out


def recv_exact(conn, n):
    buf = bytearray()
    while len(buf) < n:
        chunk = conn.recv(n - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


def send_frame(conn, ftype: int, flags: int, sid: int, payload: bytes = b""):
    n = len(payload)
    hdr = bytes([(n >> 16) & 0xFF, (n >> 8) & 0xFF, n & 0xFF, ftype, flags]) + struct.pack(">I", sid & 0x7FFFFFFF)
    conn.sendall(hdr + payload)


def encode_response_headers(enc_table: HpackTable, status: int, headers: list[tuple[bytes, bytes]],
                            use_huffman: bool = True) -> bytes:
    out = bytearray()
    if status == 200:
        out.extend(enc_int(0x80, 7, 8))  # static :status 200
    else:
        out.extend(enc_int(0x00, 4, 8))
        out.extend(enc_str(str(status).encode(), huffman=use_huffman))
    for k, v in headers:
        # Look up exact match in dynamic table to exercise indexed dynamic refs on subsequent streams
        found_dyn = None
        for i, (dn, dv) in enumerate(enc_table.entries):
            if dn == k and dv == v:
                found_dyn = 62 + i
                break
        if found_dyn is not None:
            out.extend(enc_int(0x80, 7, found_dyn))
        else:
            # Literal with incremental indexing + Huffman encoding
            out.append(0x40)
            out.extend(enc_str(k, huffman=use_huffman))
            out.extend(enc_str(v, huffman=use_huffman))
            enc_table.insert(k, v)
    return bytes(out)


def serve_h2_connection(conn, log_path: Path, lock: threading.Lock, port: int):
    preface = recv_exact(conn, 24)
    if preface != b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n":
        return
    # Send server SETTINGS (MAX_FRAME_SIZE=16384, INITIAL_WINDOW_SIZE=262144)
    send_frame(conn, 0x4, 0, 0, struct.pack(">HIHI", 0x5, 16384, 0x4, 262144))
    dec_table = HpackTable()
    enc_table = HpackTable()
    streams = {}
    ping_acks = 0
    window_updates = 0
    while True:
        hdr = recv_exact(conn, 9)
        if hdr is None:
            return
        length = (hdr[0] << 16) | (hdr[1] << 8) | hdr[2]
        ftype, flags = hdr[3], hdr[4]
        sid = struct.unpack(">I", hdr[5:9])[0] & 0x7FFFFFFF
        payload = recv_exact(conn, length) if length else b""
        if payload is None:
            return
        if ftype == 0x4:  # SETTINGS
            if not (flags & 0x1):
                send_frame(conn, 0x4, 0x1, 0, b"")
        elif ftype == 0x6:  # PING
            if flags & 0x1:
                ping_acks += 1
            else:
                send_frame(conn, 0x6, 0x1, 0, payload)
        elif ftype == 0x8:  # WINDOW_UPDATE
            window_updates += 1
        elif ftype == 0x7:  # GOAWAY
            return
        elif ftype == 0x1:  # HEADERS
            off = 0
            pad = 0
            if flags & 0x8:
                pad = payload[0]
                off += 1
            if flags & 0x20:
                off += 5
            frag = bytearray(payload[off:len(payload) - pad])
            end_headers = (flags & 0x4) != 0
            end_stream = (flags & 0x1) != 0
            while not end_headers:
                chdr = recv_exact(conn, 9)
                if chdr is None:
                    return
                clen = (chdr[0] << 16) | (chdr[1] << 8) | chdr[2]
                cpay = recv_exact(conn, clen) if clen else b""
                frag.extend(cpay)
                end_headers = (chdr[4] & 0x4) != 0
            hdrs = dec_table.decode(bytes(frag))
            streams[sid] = {"headers": hdrs, "body": bytearray(), "done": end_stream}
        elif ftype == 0x0:  # DATA
            off = 0
            pad = 0
            if flags & 0x8:
                pad = payload[0]
                off += 1
            data = payload[off:len(payload) - pad]
            st = streams.get(sid)
            if st is not None:
                st["body"].extend(data)
                if flags & 0x1:
                    st["done"] = True
            if length:
                send_frame(conn, 0x8, 0, 0, struct.pack(">I", length))
                send_frame(conn, 0x8, 0, sid, struct.pack(">I", length))

        # Dispatch any completed stream
        for done_sid in [s for s, st in streams.items() if st["done"]]:
            st = streams.pop(done_sid)
            hmap = {}
            for k, v in st["headers"]:
                hmap[k.decode("latin1").lower()] = v.decode("latin1")
            method = hmap.get(":method", "")
            path = hmap.get(":path", "/")
            ae = hmap.get("accept-encoding", "")
            body_in = bytes(st["body"])
            with lock:
                with log_path.open("a") as f:
                    f.write(json.dumps({
                        "time_ns": time.time_ns(), "port": port, "proto": "h2",
                        "stream": done_sid, "method": method, "path": path,
                        "accept_encoding": ae, "body_len": len(body_in),
                        "headers": [(k.decode("latin1"), v.decode("latin1")) for k, v in st["headers"]],
                    }) + "\n")

            status = 200
            resp_hdrs = [
                (b"x-h2-proto", b"h2"),
                (b"x-h2-stream", str(done_sid).encode()),
                (b"x-h2-accept-enc", ae.encode("latin1")),
                (b"x-h2-shared", b"hpack-dynamic-reuse-value"),
            ]
            split_continuation = False
            send_ping = False
            if path == "/h2-echo":
                out_body = f"h2-ok:{done_sid}:{ae}".encode()
            elif path == "/h2-post":
                out_body = f"post:{len(body_in)}:".encode() + body_in
            elif path == "/h2-gzip":
                resp_hdrs.append((b"content-encoding", b"gzip"))
                out_body = gzip.compress(b"h2-gzip-decoded-ok")
            elif path == "/h2-deflate":
                resp_hdrs.append((b"content-encoding", b"deflate"))
                out_body = zlib.compress(b"h2-deflate-decoded-ok")
            elif path == "/h2-large":
                out_body = (b"0123456789abcdef" * 6250)  # 100,000 bytes (>65535 initial window)
                split_continuation = True
                send_ping = True
            elif path == "/h2-reuse":
                out_body = f"stream={done_sid}".encode()
            elif path == "/proto":
                out_body = b"proto=h2"
            else:
                status = 404
                out_body = b"not-found"

            resp_hdrs.append((b"content-length", str(len(out_body)).encode()))
            hblock = encode_response_headers(enc_table, status, resp_hdrs, use_huffman=True)
            if send_ping:
                send_frame(conn, 0x6, 0, 0, b"12345678")
            if split_continuation and len(hblock) > 16:
                half = len(hblock) // 2
                send_frame(conn, 0x1, 0x0, done_sid, hblock[:half])
                send_frame(conn, 0x9, 0x4, done_sid, hblock[half:])
            else:
                hflags = 0x4 | (0x1 if not out_body else 0x0)
                send_frame(conn, 0x1, hflags, done_sid, hblock)
            if out_body:
                off = 0
                while off < len(out_body):
                    chunk = out_body[off:off + 8192]
                    off += len(chunk)
                    dflags = 0x1 if off >= len(out_body) else 0x0
                    send_frame(conn, 0x0, dflags, done_sid, chunk)


def serve_http1_connection(conn, log_path: Path, lock: threading.Lock, port: int):
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = conn.recv(4096)
        if not chunk:
            return
        data += chunk
    line = data.split(b"\r\n", 1)[0].decode("latin1")
    parts = line.split(" ")
    method = parts[0] if len(parts) > 0 else "GET"
    path = parts[1] if len(parts) > 1 else "/"
    with lock:
        with log_path.open("a") as f:
            f.write(json.dumps({
                "time_ns": time.time_ns(), "port": port, "proto": "http/1.1",
                "method": method, "path": path,
            }) + "\n")
    body = b"proto=http1.1"
    resp = (
        b"HTTP/1.1 200 OK\r\n"
        b"Content-Type: text/plain\r\n"
        b"Connection: close\r\n"
        b"Content-Length: " + str(len(body)).encode() + b"\r\n\r\n" + body
    )
    conn.sendall(resp)


def handle_client(raw_sock, ctx, h2_only: bool, log_path: Path, lock: threading.Lock, port: int):
    try:
        raw_sock.settimeout(15)
        conn = ctx.wrap_socket(raw_sock, server_side=True)
        proto = conn.selected_alpn_protocol()
        if h2_only:
            if proto != "h2":
                with lock:
                    with log_path.open("a") as f:
                        f.write(json.dumps({"time_ns": time.time_ns(), "port": port, "rejected_alpn": proto}) + "\n")
                conn.close()
                return
            serve_h2_connection(conn, log_path, lock, port)
        else:
            if proto == "h2":
                serve_h2_connection(conn, log_path, lock, port)
            else:
                serve_http1_connection(conn, log_path, lock, port)
        conn.close()
    except Exception:
        try:
            raw_sock.close()
        except Exception:
            pass


def serve_port(port: int, cert_dir: Path, h2_only: bool, log_path: Path, lock: threading.Lock):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(str(cert_dir / "server.pem"), str(cert_dir / "server.key"))
    ctx.set_alpn_protocols(["h2"] if h2_only else ["h2", "http/1.1"])
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(32)
    while True:
        client, _ = srv.accept()
        threading.Thread(
            target=handle_client,
            args=(client, ctx, h2_only, log_path, lock, port),
            daemon=True,
        ).start()


def main():
    cert_dir = Path(sys.argv[1]).resolve()
    log_path = cert_dir / "h2.jsonl"
    lock = threading.Lock()
    t1 = threading.Thread(target=serve_port, args=(18452, cert_dir, True, log_path, lock), daemon=True)
    t2 = threading.Thread(target=serve_port, args=(18453, cert_dir, False, log_path, lock), daemon=True)
    t1.start()
    t2.start()
    while True:
        time.sleep(60)


if __name__ == "__main__":
    main()
