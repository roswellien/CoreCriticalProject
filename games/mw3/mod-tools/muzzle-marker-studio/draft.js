"use strict";

const schema = "mw3-muzzle-authoring-v1";
const axisNames = ["+X", "-X", "+Y", "-Y", "+Z", "-Z"];
const markerLimit = 1000;
const firepointPattern = /^firepoint(?:0[1-9]|[1-9][0-9])$/;

function normalizeNodeName(name) {
    if (typeof name !== "string") throw new Error("A node name must be text.");
    return name.trim().toLowerCase();
}

function validAxes(axis) {
    return (
        axis &&
        axisNames.includes(axis.up) &&
        axisNames.includes(axis.forward) &&
        axis.up[1] !== axis.forward[1] &&
        Number.isFinite(axis.units) &&
        axis.units > 0
    );
}

function validateDraft(data, model) {
    if (
        data?.schema !== schema ||
        data.model?.sha256 !== model.sha256 ||
        !validAxes(data.axis) ||
        !Array.isArray(data.markers) ||
        data.markers.length > markerLimit
    ) {
        return null;
    }

    const seenIds = new Set();
    const markers = [];
    for (const marker of data.markers) {
        if (
            !marker ||
            typeof marker.id !== "string" ||
            !marker.id ||
            marker.id.length > 120 ||
            seenIds.has(marker.id) ||
            typeof marker.label !== "string" ||
            marker.label.length > 120 ||
            !Array.isArray(marker.xyz) ||
            marker.xyz.length !== 3 ||
            !marker.xyz.every(Number.isFinite) ||
            (marker.node !== null &&
                (typeof marker.node !== "string" || marker.node.length > 300)) ||
            (marker.firepoint !== undefined &&
                marker.firepoint !== null &&
                (typeof marker.firepoint !== "string" ||
                    !firepointPattern.test(normalizeNodeName(marker.firepoint))))
        ) {
            return null;
        }
        seenIds.add(marker.id);
        markers.push({
            id: marker.id,
            label: marker.label,
            xyz: [...marker.xyz],
            node: marker.node,
            ...(marker.firepoint ? { firepoint: normalizeNodeName(marker.firepoint) } : {}),
        });
    }

    const { up, forward, units } = data.axis;
    return { schema, model: { ...model }, axis: { up, forward, units }, markers };
}
