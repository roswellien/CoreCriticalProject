"""Reviewed exact archive locks for the official MW3 Remastered Models pack.

- ``OFFICIAL_MECH_RELEASE`` (1.5.7): the signed catalog entry launchers update to.
- ``PREVIOUS_OFFICIAL_MECH_RELEASE`` (1.5.6): the entry of the catalog that is live until
  1.5.7 is promoted. The gate accepts it too, so the Worker can be deployed first.
- ``PROTECTED_MECH_RELEASE`` (1.5.7): upload, read-back and protected page listing of the
  same archive. It has no catalog fields, so it cannot validate catalog data.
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
    """Reviewed exact lock for one signed catalog entry of the MW3 Remastered Models store."""

    catalog_origin: str
    bundled_runtime_capabilities: Mapping[str, int]
    minimum_runtime_version: str
    # SHA-256 of pack.json in every installed pack version that may upgrade in place.
    installed_manifest_sha256s: tuple[str, ...]

    @property
    def signed_catalog_url(self) -> str:
        return f"{self.catalog_origin}/{self.key}"


@dataclass(frozen=True, slots=True)
class ProtectedMechReleaseLock(_ProtectedListingLock):
    """Reviewed lock for uploading and listing an MW3 Remastered Models archive.

    Intentionally omits public catalog fields (catalog_origin, signed_catalog_url,
    bundled_runtime_capabilities) so the upload path cannot be used to emit or validate
    public signed catalog metadata.
    """

    etag: str | None


# Independent reviewed exact archive lock for the complete 1.5.6 store file
# (87 precise lamp placements, complete R4 torso/collar/lowered guards at both LODs).
# The live signed catalog points here until 1.5.7 is promoted. Remove this lock in a reviewed
# change once 1.5.7 is live and no rollback to 1.5.6 is wanted.
PREVIOUS_OFFICIAL_MECH_RELEASE = MechReleaseLock(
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
    minimum_runtime_version="1.0.72",
    installed_manifest_sha256s=(
        "1960eae900483b570f0ec2c91743068be0dc9b152ac96122f5c6fe2070e361a6",  # 1.4.0
        "269961f27e218e6887e124ec983d703c90c415d9ab4458d7814d973f8ad0543c",  # 1.3.0
        "25a8c05dcb9b0e8c5fb8e4290386aefb6deb4d8d6b06d2ba3b298150bb29ed1b",  # 1.5.0
        "0ae652e865ea0c6088e45dcfa81e1b377c6164eb0c97f41b06dd06098c9caadb",  # 1.5.1
        "9721c44ae673be2af0f1c2e0c4b82ccec821b4d5595b459141ccb0ac0006d7db",  # 1.5.2
        "34751d60bdf9239b08702f937f8a4d804d191b66509f81aebdcb258733b9e1f2",  # 1.5.3
    ),
)

# Reviewed exact archive lock for uploading the 1.5.7 store file and listing it on the
# protected playtest page.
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
        "lowered hip guards, and corrected Thor arm and barrel alignment. Use Mods & Packs "
        "to update. Enable headlights in the launcher and press L in game with the default "
        "controls. Requires Core Critical 1.0.79-preview or newer."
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

# Signed catalog lock for the same 1.5.7 archive. The archive identity comes from the upload
# lock above, so the file that was uploaded and the file the catalog offers cannot differ.
OFFICIAL_MECH_RELEASE = MechReleaseLock(
    pack_id=PROTECTED_MECH_RELEASE.pack_id,
    game_id=PROTECTED_MECH_RELEASE.game_id,
    version=PROTECTED_MECH_RELEASE.version,
    name=PROTECTED_MECH_RELEASE.name,
    category=PROTECTED_MECH_RELEASE.category,
    description=PROTECTED_MECH_RELEASE.description,
    install_note=PROTECTED_MECH_RELEASE.install_note,
    size_label=PROTECTED_MECH_RELEASE.size_label,
    bucket=PROTECTED_MECH_RELEASE.bucket,
    release_prefix=PROTECTED_MECH_RELEASE.release_prefix,
    filename=PROTECTED_MECH_RELEASE.filename,
    bytes=PROTECTED_MECH_RELEASE.bytes,
    sha256=PROTECTED_MECH_RELEASE.sha256,
    catalog_origin=PREVIOUS_OFFICIAL_MECH_RELEASE.catalog_origin,
    protected_site_origin=PROTECTED_MECH_RELEASE.protected_site_origin,
    bundled_runtime_capabilities=MappingProxyType(
        {
            **PREVIOUS_OFFICIAL_MECH_RELEASE.bundled_runtime_capabilities,
            # Launchers up to 1.0.77 lack this, so they are never offered this pack.
            "thor-visual-muzzle": 1,
        }
    ),
    # Launchers without a bundled runtime compare only this version, not the capabilities.
    minimum_runtime_version="1.0.79",
    installed_manifest_sha256s=(
        *PREVIOUS_OFFICIAL_MECH_RELEASE.installed_manifest_sha256s,
        "278e4d125e5d333906cee046ad3e91b0a41f6a963f941c1520ef93bf73202ec8",  # 1.5.6
    ),
)
