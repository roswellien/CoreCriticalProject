"""Decode maps.zrd calibration records without settings or filesystem access."""


def parse_maps_catalog(data: list, *, catalog: dict | None = None) -> dict[str, dict]:
    """Return mission-name keys with the editor's existing calibration defaults.

    Reader JSON represents each record as alternating names and values. Malformed
    records raise, allowing the editor to warn and the builder to refuse missing data.
    """
    # Updating a supplied catalog preserves the editor's earlier valid records if a
    # later malformed record causes its existing warning handler to run.
    if catalog is None:
        catalog = {}
    for item in data[0][1]:
        fields = {}
        for index in range(0, len(item), 2):
            fields[item[index]] = item[index + 1]
        name = fields.get("name", [""])[0]
        if name:
            catalog[name.lower()] = {
                "name": name,
                "bitmap": fields.get("bitmap", [name])[0],
                "mpp": float(fields.get("mpp", [3.5])[0]),
                "offset": [float(value) for value in fields.get("offset", [0.0, 0.0, 0.0])],
            }
    return catalog
