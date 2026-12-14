"""HTTPS signaling for the TailRemote 2.0.0 Mac host."""
import ipaddress
import json
import re
import socket
import subprocess
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener

HOST = None
TAILNET = ipaddress.ip_network("100.64.0.0/10")


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


client = build_opener(ProxyHandler({}), NoRedirect())


def origin(value):
    url = urlsplit(value)
    if (url.scheme != "https" or url.path not in ("", "/") or url.query or url.fragment
            or not re.fullmatch(r"(?:[a-zA-Z0-9-]+\.)+ts\.net(?::[0-9]+)?", url.netloc)
            or url.port == 0):
        raise ValueError("Use the TailRemote HTTPS origin on your ts.net domain, including its port.")
    return "https://" + url.netloc


def addresses():
    local = subprocess.check_output(["tailscale", "ip", "-4"], text=True, timeout=5).strip()
    remote = socket.gethostbyname(urlsplit(HOST).hostname)
    if local == remote or any(ipaddress.ip_address(ip) not in TAILNET for ip in (local, remote)):
        raise ValueError("Expected two distinct Tailscale IPv4 addresses.")
    return local, remote


def our_geometry(d):
    return d and d.get("id") == "virtual" and d.get("isVirtual") and (
        d.get("width"), d.get("height"), d.get("pixelWidth"), d.get("pixelHeight")
    ) == (2560, 1440, 5120, 2880)


def mac(path, body=None, method=None):
    data = json.dumps(body).encode() if body is not None else None
    request = Request(HOST + "/api/" + path, data,
                      {"Origin": HOST, "Content-Type": "application/json"}, method=method)
    with client.open(request, timeout=9) as response:
        return json.load(response)
