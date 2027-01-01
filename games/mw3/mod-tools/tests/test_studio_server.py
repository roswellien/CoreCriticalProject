"""Verification test for MW3 Visual Map Studio web server & API endpoints."""

import json
import re
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path
import sys

TOOLS_ROOT = Path(__file__).resolve().parents[1]
ROOT = Path(__file__).resolve().parents[4]
sys.path.insert(0, str(TOOLS_ROOT))

from editor.core.environment import STRONGEST_SUN
from editor.core.map_lighting import describe_lighting
from run_studio import StudioRequestHandler
import http.server


def test_studio_api():
    port = 8899
    server = http.server.HTTPServer(("127.0.0.1", port), StudioRequestHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    time.sleep(0.5)

    try:
        # 1. Test GET / (HTML index)
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/") as resp:
            assert resp.status == 200
            html = resp.read().decode("utf-8")
            assert "<title>MechWarrior 3 - Mod Studio</title>" in html
            assert 'href="mech-emission.html"' in html
            print("[OK] GET / returned 200 with Studio HTML")

        with urllib.request.urlopen(f"http://127.0.0.1:{port}/mech-emission.html") as resp:
            assert resp.status == 200
            assert b"Export both LODs" in resp.read()
            print("[OK] GET /mech-emission.html returned the emission workspace")

        # 1b. Test GET /api/status
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/status") as resp:
            assert resp.status == 200
            status_data = json.loads(resp.read().decode("utf-8"))
            assert status_data["status"] == "ok"
            assert "game_installed" in status_data
            assert "tools_available" in status_data
            print(f"[OK] GET /api/status returned ok (game_installed={status_data['game_installed']})")

        # 2. Test GET /api/list-packs
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/list-packs") as resp:
            assert resp.status == 200
            data = json.loads(resp.read().decode("utf-8"))
            assert data["status"] == "ok"
            assert any(p["pack_id"] == "iron_ridge_outpost" for p in data["packs"])
            print(
                f"[OK] GET /api/list-packs returned {len(data['packs'])} packs (including iron_ridge_outpost)"
            )

        # 3. Test POST /api/export-pack
        sample_pack = {
            "pack_id": "test_api_pack",
            "pack_title": "Test API Map",
            "author": "Test Author",
            "version": "1.0.0",
            "description": "Automated API test pack",
            "base_operation": "c1",
            "terrain": {
                "biome": "coastal",
                "width": 3000.0,
                "depth": 3000.0,
                "height_scale": 80.0,
                "water_level": 3.0,
                "roughness": 0.5,
            },
            "lighting": {
                "preset_name": "noon",
                "azimuth": 180.0,
                "elevation": 75.0,
                "strength": 1.0,
                "ambient": 0.3,
                "sun_color": [1, 1, 1],
                "sky_tint": [0.4, 0.6, 0.9],
                "fog_distance": 1100,
            },
            "assets": [
                {
                    "asset_id": "t1",
                    "asset_type": "turret_srm",
                    "name": "Test SRM",
                    "x": 100.0,
                    "y": 5.0,
                    "z": 200.0,
                    "yaw_deg": 45.0,
                    "faction": "enemy",
                    "health": 100,
                }
            ],
        }
        req = urllib.request.Request(
            f"http://127.0.0.1:{port}/api/export-pack",
            data=json.dumps(sample_pack).encode("utf-8"),
            headers={"Content-Type": "application/json"},
        )
        with urllib.request.urlopen(req) as resp:
            assert resp.status == 200
            res_data = json.loads(resp.read().decode("utf-8"))
            assert res_data["status"] == "ok"
            assert res_data["pack_id"] == "test_api_pack"
            print("[OK] POST /api/export-pack compiled and returned ok")

        # 3b. Test POST /api/package-pack
        req_pkg = urllib.request.Request(
            f"http://127.0.0.1:{port}/api/package-pack",
            data=json.dumps({"pack_id": "test_api_pack"}).encode("utf-8"),
            headers={"Content-Type": "application/json"},
        )
        with urllib.request.urlopen(req_pkg) as resp:
            assert resp.status == 200
            res_pkg = json.loads(resp.read().decode("utf-8"))
            assert res_pkg["status"] == "ok"
            assert "zip_name" in res_pkg
            assert (ROOT / "dist" / res_pkg["zip_name"]).is_file()
            print(f"[OK] POST /api/package-pack produced {res_pkg['zip_name']}")

        # Cleanup test pack
        import shutil

        test_folder = ROOT / "mods/map-packs/test_api_pack"
        if test_folder.is_dir():
            shutil.rmtree(test_folder)
        test_zip = ROOT / "dist/test_api_pack.zip"
        if test_zip.is_file():
            test_zip.unlink()

        # 4. Test POST /api/export-campaign
        sample_campaign = {
            "campaign_id": "test_api_campaign",
            "campaign_title": "Test Campaign",
            "author": "API Tester",
            "version": "1.0.0",
            "missions": [
                {
                    "mission_id": "m1_test",
                    "pack_id": "iron_ridge_outpost",
                    "title": "Stage 1: Beachhead",
                    "briefing_text": "Establish beachhead at Iron Ridge.",
                }
            ],
        }
        req_camp = urllib.request.Request(
            f"http://127.0.0.1:{port}/api/export-campaign",
            data=json.dumps(sample_campaign).encode("utf-8"),
            headers={"Content-Type": "application/json"},
        )
        with urllib.request.urlopen(req_camp) as resp:
            assert resp.status == 200
            res_camp = json.loads(resp.read().decode("utf-8"))
            assert res_camp["status"] == "ok"
            assert res_camp["campaign_id"] == "test_api_campaign"
            print("[OK] POST /api/export-campaign compiled and returned ok")

        # 5. Test GET /api/list-campaigns
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/list-campaigns") as resp:
            assert resp.status == 200
            data_camp = json.loads(resp.read().decode("utf-8"))
            assert data_camp["status"] == "ok"
            assert any(c["campaign_id"] == "test_api_campaign" for c in data_camp["campaigns"])
            print(f"[OK] GET /api/list-campaigns returned {len(data_camp['campaigns'])} campaigns")

        # Cleanup test campaign
        test_camp_folder = ROOT / "mods/campaign-packs/test_api_campaign"
        if test_camp_folder.is_dir():
            shutil.rmtree(test_camp_folder)

        print("\nAll Studio API tests PASSED successfully!")
    finally:
        server.shutdown()
        server.server_close()


def test_lighting_comes_from_the_export_source():
    """The page's lighting is the builder's own. Unlike the export, this needs no installed game."""
    server = http.server.HTTPServer(("127.0.0.1", 0), StudioRequestHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    address = f"http://127.0.0.1:{server.server_address[1]}/api/lighting?base="
    try:
        with urllib.request.urlopen(address + "c3") as resp:
            lighting = json.loads(resp.read().decode("utf-8"))
        assert lighting.pop("status") == "ok"
        assert lighting == json.loads(json.dumps(describe_lighting("c3")))
        try:
            urllib.request.urlopen(address + "nowhere")
            raise AssertionError("An unknown base world was accepted")
        except urllib.error.HTTPError as error:
            assert error.code == 400
    finally:
        server.shutdown()
        server.server_close()


def test_page_lighting_buttons_exist_in_python():
    """Every time-of-day button asks for a preset that Python offers and the page has no colours."""
    web = TOOLS_ROOT / "editor/web"
    page = (web / "index.html").read_text(encoding="utf-8")
    script = (web / "static/js/studio.js").read_text(encoding="utf-8")
    used = re.findall(r"applyTimeOfDayPreset\(['\"](\w+)['\"]\)", page + script)
    offered = {preset["id"] for preset in describe_lighting()["presets"]}
    assert used and set(used) <= offered
    assert "lighting.sun_color = [" not in script
    # The page reads all its sliders back at once, so a lower limit would dim a preset's sun.
    sun_slider = re.search(r'id="atmo-sun-strength".*?max="([\d.]+)"', page, re.DOTALL)
    assert float(sun_slider.group(1)) >= STRONGEST_SUN


if __name__ == "__main__":
    test_lighting_comes_from_the_export_source()
    test_page_lighting_buttons_exist_in_python()
    test_studio_api()
