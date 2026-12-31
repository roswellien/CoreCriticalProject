"""Reviewed exact archive locks for the official MW3 Remastered Models pack.

Two independent locks are defined here:
- ``OFFICIAL_MECH_RELEASE`` (1.5.6): official public signed catalog lock.
- ``PROTECTED_MECH_RELEASE`` (1.5.7): protected-website-only archive lock with no
  public catalog metadata fields, so it cannot emit or validate public catalog data.
"""

from __future__ import annotations

import html
from collections.abc import Mapping
from dataclasses import dataclass
from types import MappingProxyType
from typing import Any


@dataclass(frozen=True, slots=True)
class _ProtectedListingLock:
    """Shared identity and protected-site listing formatting for reviewed mech locks."""

    pack_id: str
    game_id: str
    version: str
    name: str
    category: str
    description: str
    install_note: str
    size_label: str
    bucket: str
    release_prefix: str
    filename: str
    bytes: int
    sha256: str
    protected_site_origin: str

    @property
    def key(self) -> str:
        return f"{self.release_prefix}/{self.filename}"

    @property
    def protected_site_url(self) -> str:
        return f"{self.protected_site_origin}/{self.key}"

    def protected_listing_json_row(self) -> dict[str, Any]:
        return {
            "id": self.pack_id,
            "file": self.filename,
            "name": self.name,
            "version": self.version,
            "bytes": self.bytes,
            "sha256": self.sha256,
            "key": self.key,
            "url": self.protected_site_url,
            "category": self.category,
            "description": self.description,
            "install_note": self.install_note,
        }

    def protected_listing_html_table_row(self) -> str:
        escaped_note = html.escape(self.install_note, quote=False)
        return (
            f'<tr data-category="{html.escape(self.category, quote=True)}">'
            f'<td><a href="{html.escape(self.protected_site_url, quote=True)}">'
            f"{html.escape(self.name, quote=False)}</a>"
            f"<br><small>Version {html.escape(self.version, quote=False)} &middot; "
            f"{escaped_note}</small></td>"
            f"<td>{html.escape(self.size_label, quote=False)}</td></tr>"
        )

    def protected_listing_checksum_line(self) -> str:
        return f"{self.sha256}  {self.key}"


@dataclass(frozen=True, slots=True)
class MechReleaseLock(_ProtectedListingLock):
    """Independent reviewed exact lock for the official 1.5.6 MW3 Remastered Models store."""

    catalog_origin: str
    bundled_runtime_capabilities: Mapping[str, int]

    @property
    def signed_catalog_url(self) -> str:
        return f"{self.catalog_origin}/{self.key}"


@dataclass(frozen=True, slots=True)
class ProtectedMechReleaseLock(_ProtectedListingLock):
    """Independent reviewed lock for a protected-website-only MW3 Remastered Models archive.

    Intentionally omits public catalog fields (catalog_origin, signed_catalog_url,
    bundled_runtime_capabilities) so a protected-only release cannot be used to emit
    or validate public signed catalog metadata.
    """

    etag: str | None


# Independent reviewed exact archive lock for the complete 1.5.6 store file
# (87 precise lamp placements, complete R4 torso/collar/lowered guards at both LODs).
# Remains the official public signed catalog lock.
OFFICIAL_MECH_RELEASE = MechReleaseLock(
    pack_id="com.mw3remaster.mw5-mechs",
    game_id="mw3",
    version="1.5.6",
    name="MW3 Remastered Models",
    category="models",
    description="18 upgraded mechs with 87 headlights and the R4 Orion.",
    install_note=(
        "Includes 87 headlights across 18 mechs and the full R4 Orion torso, collar and "
        "lowered hip guards. Use Mods & Packs to update. Enable headlights in the launcher "
        "and press L in game with the default controls. Requires a launcher with pack store "
        "support and a runtime with mech headlights v2. Tested with 1.0.74-preview."
    ),
    size_label="1.82 GB",
    bucket="core-critical-playtests",
    release_prefix="packs/2026-12-23-mechs-r1",
    filename="mw3-remastered-models-1.5.6.mw3pack",
    bytes=1824115632,
    sha256="1c50cc1fbc5323df55c7625499dbe98bab8177cc3113da10318e58e27b103a12",
    catalog_origin="https://core-critical-asset-catalog.jcblackwell84.workers.dev",
    protected_site_origin="https://playtest.corecritical.dev",
    bundled_runtime_capabilities=MappingProxyType(
        {
            "prepared-mechs": 1,
            "mesh-payload": 7,
            "normal-map": 2,
            "surface-materials": 1,
            "pack-store-container": 1,
            "mech-headlights": 2,
        }
    ),
)

# Independent reviewed exact archive lock for the protected-website-only 1.5.7 store file
# (manual download only on playtest.corecritical.dev; never exposed in the public catalog).
PROTECTED_MECH_RELEASE = ProtectedMechReleaseLock(
    pack_id="com.mw3remaster.mw5-mechs",
    game_id="mw3",
    version="1.5.7",
    name="MW3 Remastered Models",
    category="models",
    description=(
        "18 upgraded mechs with 87 headlights, the R4 Orion, and corrected Thor arm and "
        "barrel alignment."
    ),
    install_note=(
        "Includes 87 headlights across 18 mechs, the full R4 Orion torso, collar and "
        "lowered hip guards, and corrected Thor arm and barrel alignment. Manual download "
        "only from the protected playtest site; not published in the public signed catalog. "
        "Enable headlights in the launcher and press L in game with the default controls. "
        "Requires a compatible 1.0.78-preview launcher and runtime with pack store support, "
        "mech headlights v2, and thor-visual-muzzle v1."
    ),
    size_label="1.82 GB",
    bucket="core-critical-playtests",
    release_prefix="packs/2026-12-31-mechs-r1",
    filename="mw3-remastered-models-1.5.7.mw3pack",
    bytes=1824114650,
    sha256="5f408eda1b3cb20ba4343c4b035ccce827e8c58eeb502c97a766df2c7c1a113a",
    etag="89bd10a60b897bcd1431236e2942848f-28",
    protected_site_origin="https://playtest.corecritical.dev",
)
