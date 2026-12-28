"""The game's only way out: a unix socket that connects to Ubisoft's hosts.

The client sends "HOST PORT\\n" and gets "+" (connected) or "-" (refused). After that
the bytes are the game's own TLS, passed on unread. Port 0 only asks whether HOST exists.
"""
import ipaddress
import os
import re
import socket
import threading
import time

DOMAINS = ('ubi.com', 'ubisoft.com', 'ubisoft.org')
# Ubisoft's picture store at Akamai (the user allowed it, 2026-12-28). Refused, the game says DRUM-01, no internet, on the Songs
# page. This name only: the rest of akamaihd.net belongs to other companies.
HOSTS = {'ubistatic2-a.akamaihd.net'}
PORTS = {443, 51000}

# Experiment: the live-core proxy (Ibex-live-core.ubisoft.org:51000) is the game's baked-in
# default and is NXDOMAIN publicly, so the game's resolve pre-check fails and it never reaches
# the connect. PC_CORE lets us fake the resolve and shape the :51000 outcome, to find which
# failure the game tolerates (proceeds to the menu) vs. blocks on (UNISON-01). Default '': no
# change. 'refuse' = resolves but connection refused; 'close' = connects then drops; 'deadend'
# = connects and hangs silent (TLS times out).
CORE_MODE = os.environ.get('PC_CORE', '')


def is_core(host):
    return 'live-core' in host.lower()


def allowed(host, port):
    host = host.lower().rstrip('.')
    return ((port in PORTS or port == 0) and re.fullmatch(r'[a-z0-9.-]{1,253}', host) is not None
            and (host in HOSTS or any(host == d or host.endswith('.' + d) for d in DOMAINS)))


def dial(host, port):
    """Connect to a public address of HOST, never to one on this network."""
    error = OSError('no public address')
    for family, kind, proto, _, address in socket.getaddrinfo(host, port, type=socket.SOCK_STREAM):
        if not ipaddress.ip_address(address[0]).is_global:
            continue
        s = socket.socket(family, kind, proto)
        s.settimeout(8)
        try:
            s.connect(address)
            s.settimeout(None)
            return s
        except OSError as e:
            s.close()
            error = e
    raise error


def pump(a, b, count):
    try:
        while data := a.recv(65536):
            b.sendall(data)
            count[0] += len(data)
    except OSError:
        pass
    try:
        b.shutdown(socket.SHUT_WR)
    except OSError:
        pass


def serve_one(client, log):
    with client:
        line = b''
        while not line.endswith(b'\n') and len(line) < 300:
            byte = client.recv(1)
            if not byte:
                return
            line += byte
        try:
            host, port = line.decode('ascii').split()
            port = int(port)
        except ValueError:
            return
        if not allowed(host, port):
            log(f'[gateway] refused {host}:{port}')
            client.sendall(b'-')
            return
        if port == 0:
            if CORE_MODE and is_core(host):
                log(f'[gateway] core pre-check {host}: faking resolve ok (PC_CORE={CORE_MODE})')
                client.sendall(b'+')
                return
            try:
                socket.getaddrinfo(host, None)
                client.sendall(b'+')
            except OSError:
                log(f'[gateway] no such host {host}')
                client.sendall(b'-')
            return
        if CORE_MODE and is_core(host):
            if CORE_MODE == 'refuse':
                log(f'[gateway] core {host}:{port}: refusing (PC_CORE=refuse)')
                client.sendall(b'-')
                return
            client.sendall(b'+')                        # pretend the connection succeeded
            if CORE_MODE == 'close':
                log(f'[gateway] core {host}:{port}: connected then dropped (PC_CORE=close)')
                return                                  # with client: closes it now
            log(f'[gateway] core {host}:{port}: dead-end, silent (PC_CORE=deadend)')
            try:                                        # swallow the game's bytes, log the first chunk
                first = client.recv(65536)
                if first:
                    log(f'[gateway] core first {len(first)}B hex: {first[:96].hex()}')
                while client.recv(65536):
                    pass
            except OSError:
                pass
            return
        try:
            server = dial(host, port)
        except OSError as e:
            log(f'[gateway] failed {host}:{port}: {e}')
            client.sendall(b'-')
            return
        log(f'[gateway] open {host}:{port}')
        sent, received, began = [0], [0], time.monotonic()
        with server:
            client.sendall(b'+')
            back = threading.Thread(target=pump, args=(server, client, received), daemon=True)
            back.start()
            pump(client, server, sent)
            back.join()
        log(f'[gateway] closed {host}:{port} after {time.monotonic() - began:.1f} s, '
            f'{sent[0]} bytes out, {received[0]} in')


def start(path, log=print):
    listener = socket.socket(socket.AF_UNIX)
    listener.bind(str(path))
    listener.listen(64)

    def loop():
        while True:
            client, _ = listener.accept()
            threading.Thread(target=serve_one, args=(client, log), daemon=True).start()
    threading.Thread(target=loop, daemon=True).start()
    return listener
