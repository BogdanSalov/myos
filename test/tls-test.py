#!/usr/bin/env python3
"""
TLS client test: boots MyOS in QEMU (user networking, host = 10.0.2.2) and
runs wget in the guest's shell (serial console, mode "single") against TLS
servers on this host with a test CA made here (openssl):

  - plain HTTP: the test CA for the guest (wget over HTTP)
  - TLS 1.3 only, ECDSA P-256 certificate: 300 KB body, a chunked body, a
    redirect to the TLS 1.2 server; the body goes back to this host with nc
    and must be the same bytes
  - TLS 1.2 only, RSA 2048 certificate
  - optionally, HTTP/2 ALPN and HTTP/1.1 fallback using curl (host nghttpd)
  - without the test CA (the Mozilla bundle on the disk) the certificate is
    refused; --no-check-certificate accepts it

The image must boot into mode "single" with networking:
  make BOOT_ARGS="single ip=qemu" && test/tls-test.py build/myos.img
  test/tls-test.py build/myos.img --http2  # requires host nghttpd (nghttp2-server)
"""

import argparse, glob, http.server, os, shutil, socket, ssl, subprocess, sys, threading, time

failed = 0
def check(name, ok, extra=""):
    global failed
    print("tls-test: %s: %s%s" % (name, "ok" if ok else "FAILED", (" (" + extra + ")") if extra else ""), flush=True)
    if not ok:
        failed += 1

def openssl(*args):
    subprocess.run(["openssl"] + list(args), check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def make_certs(d):
    """Test CA, an ECDSA and an RSA server certificate for 10.0.2.2"""
    os.makedirs(d, exist_ok=True)
    openssl("req", "-x509", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256", "-nodes",
            "-keyout", d + "/ca.key", "-out", d + "/ca.pem", "-days", "30", "-subj", "/CN=MyOS test CA",
            "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign")
    ext = d + "/ext.cnf"
    with open(ext, "w") as f:
        f.write("subjectAltName=IP:10.0.2.2,DNS:tls.test\nextendedKeyUsage=serverAuth\n")
    for name, key in (("ec", ["-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:P-256"]),
                      ("rsa", ["-newkey", "rsa:2048"])):
        openssl("req", *key, "-nodes", "-keyout", "%s/%s.key" % (d, name), "-out", "%s/%s.csr" % (d, name),
                "-subj", "/CN=10.0.2.2")
        openssl("x509", "-req", "-in", "%s/%s.csr" % (d, name), "-CA", d + "/ca.pem", "-CAkey", d + "/ca.key",
                "-CAcreateserial", "-out", "%s/%s.pem" % (d, name), "-days", "2", "-extfile", ext)

BODY = os.urandom(300 * 1024)
CHUNKED = os.urandom(100000)

def handler(files, redirect_to):
    class H(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        def log_message(self, *a): pass
        def send_body(self, data, ctype="application/octet-stream"):
            self.send_response(200)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(data)
        def do_GET(self):
            if self.path in files:
                self.send_body(files[self.path])
            elif self.path == "/chunked":
                self.send_response(200)
                self.send_header("Transfer-Encoding", "chunked")
                self.send_header("Connection", "close")
                self.end_headers()
                for i in range(0, len(CHUNKED), 7777):
                    part = CHUNKED[i:i + 7777]
                    self.wfile.write(b"%x\r\n" % len(part) + part + b"\r\n")
                self.wfile.write(b"0\r\n\r\n")
            elif self.path == "/redir" and redirect_to:
                self.send_response(302)
                self.send_header("Location", redirect_to)
                self.send_header("Content-Length", "0")
                self.send_header("Connection", "close")
                self.end_headers()
            else:
                self.send_error(404)
    return H

def serve(port, files, ctx=None, redirect_to=None):
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), handler(files, redirect_to))
    if ctx:
        srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--http2", action="store_true", help="also test curl against host nghttpd")
    a = ap.parse_args()
    if a.http2 and not shutil.which("nghttpd"):
        ap.error("--http2 requires host nghttpd (nghttp2-server)")

    base = 24000 + (os.getpid() % 2000) * 6
    p_http, p_tls13, p_tls12, p_back, p_ser = base, base + 1, base + 2, base + 3, base + 4
    d = "build/tls-test"
    make_certs(d)
    with open(d + "/ca.pem", "rb") as f:
        ca = f.read()
    serve(p_http, {"/ca.pem": ca})
    c13 = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    c13.minimum_version = ssl.TLSVersion.TLSv1_3
    c13.load_cert_chain(d + "/ec.pem", d + "/ec.key")
    c12 = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    c12.maximum_version = ssl.TLSVersion.TLSv1_2
    c12.load_cert_chain(d + "/rsa.pem", d + "/rsa.key")
    serve(p_tls13, {"/data": BODY}, c13, "https://10.0.2.2:%d/data" % p_tls12)
    serve(p_tls12, {"/data": BODY}, c12)
    back = socket.socket()
    back.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    back.bind(("127.0.0.1", p_back))
    back.listen(1)
    received = bytearray()
    def take_back():
        c, _ = back.accept()
        while True:
            x = c.recv(65536)
            if not x:
                break
            received.extend(x)
        c.close()
    threading.Thread(target=take_back, daemon=True).start()

    run_img = "build/tls-test-run.img"
    shutil.copy(a.image, run_img)
    code = (glob.glob("/usr/share/edk2/ovmf/OVMF_CODE.fd") + glob.glob("/usr/share/OVMF/OVMF_CODE_4M.fd") +
            glob.glob("/usr/share/OVMF/OVMF_CODE.fd"))[0]
    vars_ = (glob.glob("/usr/share/edk2/ovmf/OVMF_VARS.fd") + glob.glob("/usr/share/OVMF/OVMF_VARS_4M.fd") +
             glob.glob("/usr/share/OVMF/OVMF_VARS.fd"))[0]
    shutil.copy(vars_, "build/tls-test-vars.fd")
    ser_l = socket.socket()
    ser_l.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ser_l.bind(("127.0.0.1", p_ser))
    ser_l.listen(1)
    cmd = [os.environ.get("QEMU", "qemu-system-x86_64"), "-machine", "q35", "-device", "intel-iommu,aw-bits=48,caching-mode=on", "-m", "256", "-smp", str(a.smp),
           "-cpu", os.environ.get("QEMU_CPU", "max"), "-display", "none", "-no-reboot",
           "-drive", "if=pflash,format=raw,readonly=on,file=" + code,
           "-drive", "if=pflash,format=raw,file=build/tls-test-vars.fd",
           "-drive", "file=%s,format=raw,if=none,id=disk" % run_img, "-device", "nvme,drive=disk,serial=TEST",
           "-netdev", "user,id=n0", "-device", "e1000e,netdev=n0",
           "-serial", "tcp:127.0.0.1:%d" % p_ser]
    h2_server = None
    h2_body = b"MyOS HTTP2 test payload"
    if a.http2:
        h2_root = d + "/htdocs"
        os.makedirs(h2_root, exist_ok=True)
        with open(h2_root + "/h2.txt", "wb") as f:
            f.write(h2_body)
        h2_server = subprocess.Popen(["nghttpd", "--address=127.0.0.1", "--htdocs=" + h2_root,
                                      str(base + 5), d + "/ec.key", d + "/ec.pem"],
                                     stdout=subprocess.DEVNULL)
    q = subprocess.Popen(cmd)
    ser_l.settimeout(30)
    ser, _ = ser_l.accept()
    ser.setblocking(False)
    log = bytearray()
    def pump():
        try:
            while True:
                x = ser.recv(65536)
                if not x:
                    break
                log.extend(x)
        except BlockingIOError:
            pass
    def sh(cmd, expect, timeout=60):
        """Runs cmd in the guest's shell; the output after it, if expect shows up"""
        pump()
        start = len(log)
        ser.setblocking(True)
        ser.sendall(cmd.encode() + b"\n")
        ser.setblocking(False)
        end = time.time() + timeout
        while time.time() < end:
            pump()
            out = log[start:]
            if expect.encode() in out and out.rstrip().endswith(b"$"):
                return True
            time.sleep(0.1)
        return False

    try:
        end = time.time() + a.timeout
        while time.time() < end and b" $ " not in log:
            pump()
            if b"random: crng" in log and b"init:" in log:
                ser.setblocking(True); ser.sendall(b"\n"); ser.setblocking(False)
            time.sleep(0.5)
        check("boot to the shell", b" $ " in log)
        h = "10.0.2.2"
        check("HTTP: the test CA", sh("wget -O /tmp/ca.pem http://%s:%d/ca.pem" % (h, p_http), "saved %d bytes" % len(ca)))
        # No scheme = http:// (it used to print the usage)
        check("URL without http://", sh("wget -O /tmp/ca2.pem %s:%d/ca.pem" % (h, p_http), "saved %d bytes" % len(ca)))
        if a.http2:
            check("curl HTTP/2 ALPN and response body",
                  sh("curl -fsS --http2 --cacert /tmp/ca.pem -w 'HTTP_VERSION=%%{http_version}' https://%s:%d/h2.txt" % (h, base + 5),
                     h2_body.decode() + "HTTP_VERSION=2", 120))
            check("curl HTTP/1.1 fallback",
                  sh("curl -fsS --http2 --cacert /tmp/ca.pem -o /tmp/curl-fallback -w 'HTTP_VERSION=%%{http_version}' https://%s:%d/data" % (h, p_tls12),
                     "HTTP_VERSION=1.1", 120))
        t0 = time.time()
        check("TLS 1.3 (ECDSA): 300 KB", sh("wget --ca-certificate /tmp/ca.pem -O /tmp/d13 https://%s:%d/data" % (h, p_tls13),
                                            "saved %d bytes" % len(BODY), 120) and b"TLSv1.3" in log[-4000:],
              "%.1f s" % (time.time() - t0))
        sh("nc %s %d < /tmp/d13" % (h, p_back), "", 30)
        deadline = time.time() + 10
        while len(received) < len(BODY) and time.time() < deadline:
            time.sleep(0.2)
        check("TLS 1.3: the same bytes back", bytes(received) == BODY, "%d bytes" % len(received))
        check("TLS 1.3: chunked body", sh("wget --ca-certificate /tmp/ca.pem -O /tmp/ch https://%s:%d/chunked" % (h, p_tls13),
                                          "saved %d bytes" % len(CHUNKED), 120))
        check("redirect to the TLS 1.2 server (RSA)",
              sh("wget --ca-certificate /tmp/ca.pem -O /tmp/d12 https://%s:%d/redir" % (h, p_tls13),
                 "saved %d bytes" % len(BODY), 120) and b"HTTP 302" in log[-4000:] and b"TLSv1.2" in log[-4000:])
        check("unknown CA refused (Mozilla bundle)",
              sh("wget -O /tmp/x https://%s:%d/data" % (h, p_tls13), "not trusted", 120))
        check("--no-check-certificate", sh("wget --no-check-certificate -O /tmp/x https://%s:%d/data" % (h, p_tls12),
                                           "saved %d bytes" % len(BODY), 120))
        pump()
        check("no kernel BUG/panic", b"BUG:" not in log and b"PANIC" not in log)
    finally:
        q.kill()
        if h2_server is not None:
            h2_server.terminate()
            h2_server.wait(timeout=5)
        with open("build/tls-test.log", "wb") as f:
            f.write(log)
    print("tls-test: %s (log build/tls-test.log)" % ("passed" if failed == 0 else "%d FAILED" % failed))
    sys.exit(1 if failed else 0)

main()
