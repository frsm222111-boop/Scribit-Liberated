#!/usr/bin/env python3
"""Security and regression tests for hardened host-side tools and scripts."""

import importlib.util
import socket
import subprocess
import sys
import threading
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parent.parent


def _load_module(name: str, rel_path: str):
    spec = importlib.util.spec_from_file_location(name, REPO_ROOT / rel_path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


tools_conv = _load_module("tools_svg_conv", "tools/scribit_svg_to_gcode.py")
gui_conv = _load_module("gui_svg_conv", "gui-app/resources/scripts/scribit_svg_to_gcode.py")
espota_mod = _load_module("espota_mod", "gui-app/resources/python/espota.py")
offline_md = _load_module("offline_md", "docs/support-scribit-design/offline-md.py")


class TestSvgConvertersSecurity:
    @pytest.mark.parametrize("mod", [tools_conv, gui_conv])
    def test_rejects_doctype_and_entity_declarations(self, mod, tmp_path):
        dtd_svg = tmp_path / "dtd.svg"
        dtd_svg.write_text(
            '<?xml version="1.0"?>'
            '<!DOCTYPE svg [<!ENTITY x "AAAA">]>'
            '<svg xmlns="http://www.w3.org/2000/svg"><path d="M 0 0 L 10 10"/></svg>',
            encoding="utf-8",
        )
        with pytest.raises(ValueError, match="DOCTYPE|ENTITY"):
            mod.parse_svg_paths(dtd_svg)

    @pytest.mark.parametrize("mod", [tools_conv, gui_conv])
    def test_caps_extreme_arc_tessellation(self, mod):
        pts = mod.parse_path_to_points("M 0 0 A 1000000000 1000000000 0 0 1 100 100", resolution=0.1)
        assert len(pts) <= mod.MAX_ARC_STEPS + 2

    @pytest.mark.parametrize("mod", [tools_conv, gui_conv])
    def test_truncated_arc_does_not_crash(self, mod):
        pts = mod.parse_path_to_points("M 0 0 A 10 10 0", resolution=5.0)
        assert len(pts) >= 1

    def test_gui_converter_height_without_width(self, tmp_path):
        svg = tmp_path / "height_only.svg"
        svg.write_text(
            '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100" height="50mm">'
            '<path d="M 0 0 L 50 50"/></svg>',
            encoding="utf-8",
        )
        paths, scale = gui_conv.parse_svg_paths(svg)
        assert len(paths) == 1
        assert scale == pytest.approx(0.5)

    def test_tools_converter_valid_sample_svg(self):
        sample = REPO_ROOT / "test_simple.svg"
        paths = tools_conv.parse_svg_paths(sample)
        assert len(paths) >= 1
        gcode, _, _ = tools_conv.svg_to_gcode(sample, 2000, 1200, 1200)
        assert any(line.startswith("G1 X") for line in gcode)

    @pytest.mark.parametrize(
        "bad_ip",
        [
            "192.168.240.1@evil.example",
            "127.0.0.1:9000/admin#",
            "169.254.169.254",
            "127.0.0.1",
            "8.8.8.8",
            "not-an-ip",
            "",
        ],
    )
    def test_upload_gcode_rejects_ssrf_and_invalid_ips(self, bad_ip):
        assert tools_conv.upload_gcode("G1 X0 Y0", bad_ip, quiet=True) is False

    def test_allowed_device_ip_accepts_private_ipv4(self):
        assert tools_conv._is_allowed_device_ip("192.168.240.1") is True
        assert tools_conv._is_allowed_device_ip("10.0.0.42") is True
        assert tools_conv._is_allowed_device_ip("172.16.5.10") is True


class TestEspotaSecurity:
    def test_rejects_invalid_ip_and_empty_file(self, tmp_path):
        empty = tmp_path / "empty.bin"
        empty.write_bytes(b"")
        assert espota_mod.serve("not-an-ip", "0.0.0.0", 3232, 41234, "", str(empty)) == 1
        assert espota_mod.serve("192.168.240.1", "0.0.0.0", 3232, 41234, "", str(empty)) == 1
        assert espota_mod.serve("192.168.240.1", "0.0.0.0", 70000, 41234, "", str(empty)) == 1

    def test_rejects_port_zero(self, tmp_path):
        payload_file = tmp_path / "test.bin"
        payload_file.write_bytes(b"SCRIBIT_TEST_BIN")
        assert espota_mod.serve("127.0.0.1", "127.0.0.1", 3232, 0, "", str(payload_file)) == 1

    def test_loopback_ota_end_to_end_with_explicit_port(self, tmp_path):
        payload = b"SCRIBIT_TEST_BIN" * 64
        bin_file = tmp_path / "test.bin"
        bin_file.write_bytes(payload)

        # Find a free TCP port
        probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        probe.bind(("127.0.0.1", 0))
        host_port = probe.getsockname()[1]
        probe.close()

        udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        udp_sock.bind(("127.0.0.1", 0))
        udp_port = udp_sock.getsockname()[1]
        received = bytearray()

        def mock_esp():
            udp_sock.settimeout(5)
            data, addr = udp_sock.recvfrom(256)
            parts = data.decode().strip().split()
            assert int(parts[1]) == host_port
            assert int(parts[2]) == len(payload)
            udp_sock.sendto(f"OK {len(payload)}".encode(), addr)
            tcp = socket.create_connection(("127.0.0.1", host_port), timeout=5)
            try:
                while len(received) < len(payload):
                    chunk = tcp.recv(1024)
                    if not chunk:
                        break
                    received.extend(chunk)
                    tcp.sendall(b"OK")
            finally:
                tcp.close()
                udp_sock.close()

        t = threading.Thread(target=mock_esp, daemon=True)
        t.start()
        espota_mod.TIMEOUT = 2
        rc = espota_mod.serve("127.0.0.1", "127.0.0.1", udp_port, host_port, "", str(bin_file))
        t.join(timeout=5)
        assert rc == 0
        assert bytes(received) == payload


class TestOfflineMdSecurity:
    @pytest.mark.parametrize(
        "blocked_url",
        [
            "http://127.0.0.1/secret.png",
            "http://169.254.169.254/latest/meta-data",
            "http://192.168.1.1/admin.png",
            "http://10.0.0.1/img.png",
            "ftp://example.com/a.png",
            "file:///etc/passwd",
        ],
    )
    def test_blocks_private_and_disallowed_urls(self, blocked_url):
        with pytest.raises(ValueError):
            offline_md.validate_public_url(blocked_url)

    def test_sanitizes_dangerous_extensions_and_windows_reserved_names(self):
        assert offline_md.sanitize_filename("https://example.com/payload.exe").endswith(".jpg")
        assert offline_md.sanitize_filename("https://example.com/xss.svg").endswith(".jpg")
        assert offline_md.sanitize_filename("https://example.com/CON.png") == "_CON.png"
        assert offline_md.sanitize_filename("https://example.com/../../etc/passwd.png") == "passwd.png"


class TestBuildGeneratorsSecurity:
    def test_gen_web_ui_deterministic_and_rejects_bad_filenames(self, tmp_path):
        data_dir = tmp_path / "data"
        data_dir.mkdir()
        (data_dir / "index.html").write_text("<html><body>ok</body></html>\r\n", encoding="utf-8")

        out1 = tmp_path / "web_ui_1.h"
        out2 = tmp_path / "web_ui_2.h"
        r1 = subprocess.run(
            [sys.executable, str(REPO_ROOT / "tools/gen_web_ui.py"), "--data", str(data_dir), "--out", str(out1)],
            capture_output=True, text=True, check=False,
        )
        r2 = subprocess.run(
            [sys.executable, str(REPO_ROOT / "tools/gen_web_ui.py"), "--data", str(data_dir), "--out", str(out2)],
            capture_output=True, text=True, check=False,
        )
        assert r1.returncode == 0 and r2.returncode == 0
        assert out1.read_bytes() == out2.read_bytes()

        # Identifier collision: a-b.js and a_b.js both sanitize to EMB_a_b_js
        (data_dir / "a-b.js").write_text("1;", encoding="utf-8")
        (data_dir / "a_b.js").write_text("2;", encoding="utf-8")
        r_coll = subprocess.run(
            [sys.executable, str(REPO_ROOT / "tools/gen_web_ui.py"), "--data", str(data_dir), "--out", str(tmp_path / "coll.h")],
            capture_output=True, text=True, check=False,
        )
        assert r_coll.returncode != 0
        assert "collision" in r_coll.stderr.lower()
