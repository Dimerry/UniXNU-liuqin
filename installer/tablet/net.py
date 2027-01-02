# SPDX-License-Identifier: BSD-2-Clause-Patent
# Adapted from https://github.com/yzddmr6/onepluspad-2pro-macos, boot/installer/erhai-net.
"""Wi-Fi of the installer through wpa_supplicant's control socket. Names and passwords stay in this program's memory and in wpa_supplicant's.
Also an HTTP proxy for everything that is downloaded, if the user names one."""
import email.utils
import http.client
import json
import os
import re
import socket
import subprocess
import tempfile
import time
import urllib.request
from collections import deque
from pathlib import Path

PROBE = 'http://captive.apple.com/hotspot-detect.html'
CONTROL, CONFIG, NAMES = Path('/run/wpa_supplicant'), Path('/run/wpa_supplicant.conf'), Path('/run/resolv.conf')
def _saved_path():
    given = os.environ.get('INSTALLER_WIFI_SAVED')
    if given:
        return Path(given)
    if Path('/run').is_dir() and os.access('/run', os.W_OK):
        return Path('/run/installer-wifi.json')
    return Path(tempfile.gettempdir()) / f'installer-wifi-{os.getpid()}.json'


SAVED = _saved_path()


def saved():
    """Saved passwords by network name, kept in /run across installer restarts and self-updates."""
    try:
        data = json.loads(SAVED.read_text())
    except (OSError, ValueError, TypeError):
        return {}
    if not isinstance(data, dict):
        return {}
    return {name: password for name, password in data.items() if isinstance(name, str) and isinstance(password, str)}


def remember(name, password):
    """Remember a password that just worked; the next Wi-Fi page fills it in but still waits for the user."""
    if not isinstance(name, str) or not name or not isinstance(password, str) or not password:
        return
    networks = saved()
    if networks.get(name) == password:
        return
    networks[name] = password
    try:
        SAVED.parent.mkdir(parents=True, exist_ok=True)
        temporary = SAVED.with_name(SAVED.name + '.tmp')
        temporary.write_text(json.dumps(networks, ensure_ascii=False, sort_keys=True) + '\n')
        os.chmod(temporary, 0o600)
        os.replace(temporary, SAVED)
    except OSError:
        pass


class Failed(Exception):
    """`why` is one of: radio, scan, password, timeout, address, internet, page, proxy."""

    def __init__(self, why):
        super().__init__(why)
        self.why = why


def interface(seconds=20):
    """The radio's firmware is loaded after the start: wait for it."""
    for _ in range(seconds * 2):
        for path in sorted(Path('/sys/class/net').iterdir()):
            if (path / 'phy80211').exists():
                return path.name
        time.sleep(0.5)
    raise Failed('radio')


def readable(name):
    """wpa_supplicant prints names with escapes; the bytes are usually UTF-8."""
    known = {b'n': b'\n', b'r': b'\r', b't': b'\t', b'e': b'\x1b'}
    raw = re.sub(rb'\\(x[0-9a-fA-F]{2}|.)',
                 lambda m: bytes([int(m.group(1)[1:], 16)]) if m.group(1)[:1] == b'x' else known.get(m.group(1), m.group(1)), name.encode())
    return raw.decode('utf-8', 'replace')


def address(name):
    """The radio's own files hold no address for it, and without one it does not start: give it a random one of the local kind."""
    if not int((Path('/sys/class/net') / name / 'address').read_text().strip().replace(':', ''), 16):
        raw = bytearray(os.urandom(6))
        raw[0] = raw[0] & 0xfc | 2
        subprocess.run(['ip', 'link', 'set', name, 'address', raw.hex(':')], check=True)


class Wifi:
    def __init__(self):
        self.name, self.events = interface(), deque()
        if not (CONTROL / self.name).exists():
            CONFIG.write_text(f'ctrl_interface={CONTROL}\nupdate_config=0\n')
            address(self.name)
            subprocess.run(['ip', 'link', 'set', self.name, 'up'], check=True)
            subprocess.run(['wpa_supplicant', '-B', '-i', self.name, '-c', CONFIG], check=True, stdout=subprocess.DEVNULL)
            for _ in range(50):
                if (CONTROL / self.name).exists():
                    break
                time.sleep(0.1)
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
        self.socket.bind(f'\0installer-{os.getpid()}-{id(self)}')
        self.socket.connect(str(CONTROL / self.name))
        self.request('ATTACH')

    def request(self, command):
        self.socket.settimeout(10)
        self.socket.send(command.encode())
        while True:
            reply = self.socket.recv(65536).decode(errors='replace')
            if not reply.startswith('<'):
                return reply.strip()
            self.events.append(reply)      # it came between the question and its answer: event() is told of it

    def event(self, seconds):
        if self.events:
            return self.events.popleft().split('>', 1)[1]
        self.socket.settimeout(seconds)
        try:
            while True:
                reply = self.socket.recv(65536).decode(errors='replace')
                if reply.startswith('<'):
                    return reply.split('>', 1)[1]
        except TimeoutError:
            return ''

    def status(self):
        return dict(line.split('=', 1) for line in self.request('STATUS').splitlines() if '=' in line)

    def connected(self):
        """The name of the network, once there is an address."""
        status = self.status()
        return readable(status.get('ssid', '')) if status.get('wpa_state') == 'COMPLETED' and status.get('ip_address') else None

    def heard(self):
        """Every access point of the last scans. An answer ends at 4096 bytes, about 90 of them, so SCAN_RESULTS leaves out the rest without a
        word (a block of flats has 150); BSS goes on from any number. A last entry without the line behind it is cut off."""
        first = 0
        while True:
            reply = self.request(f'BSS RANGE={first}- MASK=0x21881')      # id, level, flags, ssid, and a line between two
            entries = [dict(line.split('=', 1) for line in entry.splitlines() if '=' in line)
                       for entry in re.split(r'^(?:====|####)$', reply, flags=re.M)[:-1]]
            if not entries:
                return
            yield from entries
            first = int(entries[-1]['id']) + 1

    def scan(self):
        """[{name, bars 0-4, secure}], the strongest first."""
        self.request('PING')
        self.events.clear()      # an older scan's
        if self.request('SCAN') not in ('OK', 'FAIL-BUSY'):
            raise Failed('scan')
        end = time.monotonic() + 15
        while time.monotonic() < end and not self.event(2).startswith('CTRL-EVENT-SCAN-RESULTS'):
            pass
        best = {}
        for one in self.heard():
            name, level = readable(one.get('ssid', '')), int(one['level'])
            if not name.strip('\0 ') or (name in best and level <= best[name][0]):
                continue
            best[name] = (level, any(word in one['flags'] for word in ('WPA', 'WEP', 'SAE', 'RSN')))
        return [dict(name=name, bars=sum(level > limit for limit in (-90, -80, -70, -60)), secure=secure)
                for name, (level, secure) in sorted(best.items(), key=lambda item: -item[1][0])]

    def connect(self, name, password=''):
        self.request('REMOVE_NETWORK all')
        network = self.request('ADD_NETWORK')
        settings = [('ssid', name.encode().hex()), ('scan_ssid', '1')]
        if password:
            settings += [('key_mgmt', 'WPA-PSK WPA-PSK-SHA256 SAE'), ('ieee80211w', '1'), ('psk', f'"{password}"'), ('sae_password', f'"{password}"')]
        else:
            settings += [('key_mgmt', 'NONE')]
        for key, value in settings:
            if self.request(f'SET_NETWORK {network} {key} {value}') != 'OK':
                raise Failed('password')
        self.events.clear()      # what became of the network before this one
        self.request(f'SELECT_NETWORK {network}')
        end = time.monotonic() + 30
        while self.status().get('wpa_state') != 'COMPLETED':
            event = self.event(1)
            if 'reason=WRONG_KEY' in event or 'CTRL-EVENT-AUTH-REJECT' in event:
                self.request(f'DISABLE_NETWORK {network}')
                raise Failed('password')
            if time.monotonic() > end:
                self.request(f'DISABLE_NETWORK {network}')
                raise Failed('timeout')
        try:
            lease(self.name)
        except Failed:
            self.leave()
            raise

    def leave(self):
        self.request('REMOVE_NETWORK all')


def lease(name):
    if subprocess.run(['udhcpc', '-i', name, '-n', '-q', '-f', '-t', '8', '-T', '3', '-s', '/etc/udhcpc.script'],
                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        raise Failed('address')
    if not proxy() and not re.search(r'^nameserver\s', NAMES.read_text() if NAMES.is_file() else '', re.M):
        raise Failed('internet')      # a proxy looks the names up itself
    reach()


def cable():
    """A wired network, as a dock or the test machine has it."""
    for path in sorted(Path('/sys/class/net').iterdir()):
        if (path / 'device').exists() and not (path / 'phy80211').exists():
            subprocess.run(['ip', 'link', 'set', path.name, 'up'], check=True)
            for _ in range(10):
                if (path / 'carrier').read_text().strip() == '1':
                    lease(path.name)
                    return True
                time.sleep(0.2)
    return False


def proxy():
    return os.environ.get('https_proxy', '').removeprefix('http://')


def use_proxy(text):
    """'host:port', or nothing for none; whether it was one of these. The environment is where urllib looks, and a newer installer that
    goes on from this one gets it with the rest."""
    given = re.fullmatch(r'(?:http://)?([A-Za-z0-9.-]+:[0-9]{1,5})/?', text.strip())
    if text.strip() and not given:
        return False
    for name in ('http_proxy', 'https_proxy'):
        os.environ.pop(name, None)
        if given:
            os.environ[name] = 'http://' + given[1]
    return True


class _Connection(http.client.HTTPSConnection):
    """An address that does not answer gets five seconds, not the whole time of the request: a name often has several, and another one does."""
    def connect(self):
        whole, self.timeout = self.timeout, 5
        super().connect()
        self.sock.settimeout(whole)


class _Https(urllib.request.HTTPSHandler):
    def https_open(self, request):
        return self.do_open(_Connection, request)


def fetch(url, **headers):
    return urllib.request.build_opener(_Https()).open(urllib.request.Request(url, headers=headers), timeout=20)


def reach():
    """Whether Apple answers through this network: one that wants a sign-in on a web page answers in its place. The same answer has the
    date, which TLS needs and the tablet's clock, counting from its own zero, does not know. Everything that is downloaded is still checked
    by TLS and by its checksum."""
    try:
        with urllib.request.build_opener().open(PROBE, timeout=10) as reply:
            text, date, age = reply.read(4096), reply.headers['Date'], reply.headers.get('Age', 0)
    except (OSError, http.client.HTTPException) as error:
        print('no answer from the internet:', type(error).__name__, flush=True)
        raise Failed('proxy' if proxy() else 'internet') from error
    if b'Success' not in text:
        raise Failed('page')
    try:
        now = email.utils.parsedate_to_datetime(date).timestamp() + int(age)
        if abs(now - time.time()) > 60:
            time.clock_settime(time.CLOCK_REALTIME, now)
    except (TypeError, ValueError) as error:
        print('no date from the network:', type(error).__name__, flush=True)
