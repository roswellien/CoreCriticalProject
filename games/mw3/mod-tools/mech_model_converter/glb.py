"""Read the static triangle/rigid-skin GLB 2 subset, without executing extensions."""

import io
import json
import math
import struct

from .data import (
    Budget,
    fields,
    identity,
    matrix,
    multiply,
    normal,
    number,
    point,
    require,
    unique_pairs,
    vector,
)

MAX_NODES = 4096
MAX_DEPTH = 128
MAX_PRIMITIVES = 4096


class AccessorRows:
    """Read a validated binary attribute without retaining scene-sized row arrays."""

    def __init__(self, data, offset, stride, count, fmt, maximum):
        self.data, self.offset, self.stride = data, offset, stride
        self.count, self.fmt, self.maximum = count, fmt, maximum

    def __len__(self):
        return self.count

    def __getitem__(self, index):
        if isinstance(index, slice):
            return [self[i] for i in range(*index.indices(self.count))]
        if index < 0:
            index += self.count
        if not 0 <= index < self.count:
            raise IndexError(index)
        row = list(struct.unpack_from(self.fmt, self.data, self.offset + index*self.stride))
        require(all(math.isfinite(value) for value in row), "accessor", "nonfinite attribute")
        if self.maximum is not None:
            row = [value/self.maximum for value in row]
        return row


class Glb:
    def item(self, key, index):
        values = self.doc.get(key, [])
        require(type(index) is int and 0 <= index < len(values), key, "invalid index")
        return values[index]

    def __init__(self, path, budget=None, *, lazy_accessors=False):
        self.budget = budget if budget is not None else Budget()
        self.lazy_accessors = lazy_accessors
        require(path.stat().st_size <= 512 * 1024 * 1024, path, "GLB exceeds 512 MiB")
        self.budget.allocate(path.stat().st_size * (1 if lazy_accessors else 3), path)
        data = path.read_bytes()
        require(len(data) >= 20, path, "truncated GLB")
        magic, version, size = struct.unpack_from("<4sII", data)
        require((magic, version, size) == (b"glTF", 2, len(data)), path, "invalid GLB 2 header")
        chunks = []
        offset = 12
        while offset < len(data):
            require(offset + 8 <= len(data), path, "truncated chunk")
            size, kind = struct.unpack_from("<II", data, offset)
            offset += 8
            require(size % 4 == 0 and offset + size <= len(data), path, "invalid chunk length")
            # Donor reads keep a view into one immutable file buffer. The
            # converter's existing eager path and reservations remain unchanged.
            chunk = memoryview(data)[offset : offset + size] if lazy_accessors else data[offset : offset + size]
            chunks.append((kind, chunk))
            offset += size
        require(
            [k for k, _ in chunks] == [0x4E4F534A, 0x004E4942], path, "expected JSON and BIN chunks"
        )
        self.budget.allocate(len(chunks[0][1]) * 32, "GLB JSON")
        self.doc = json.loads(
            bytes(chunks[0][1]) if lazy_accessors else chunks[0][1],
            object_pairs_hook=unique_pairs,
            parse_constant=lambda value: number(float(value), str(path)),
        )
        self.binary = chunks[1][1]
        require(self.doc.get("asset", {}).get("version") == "2.0", path, "unsupported glTF version")
        require(not self.doc.get("extensionsRequired"), path, "required extensions unsupported")
        buffers = self.doc.get("buffers", [])
        require(
            len(buffers) == 1
            and "uri" not in buffers[0]
            and type(buffers[0].get("byteLength")) is int
            and buffers[0]["byteLength"] >= 0
            and 0 <= len(self.binary) - buffers[0]["byteLength"] <= 3,
            path,
            "only embedded GLB buffers supported",
        )
        self.binary = self.binary[: buffers[0]["byteLength"]]

    def view(self, index):
        view = self.item("bufferViews", index)
        require(
            view.get("buffer", 0) == 0 and not view.get("extensions"),
            "bufferView",
            "unsupported buffer",
        )
        start, size = view.get("byteOffset", 0), view["byteLength"]
        require(
            type(start) is int
            and type(size) is int
            and start >= 0
            and size >= 0
            and start + size <= len(self.binary),
            "bufferView",
            "out of bounds",
        )
        return memoryview(self.binary)[start : start + size], view

    def accessor(self, index, expected, components=(5126,), normalized=False):
        accessor = self.item("accessors", index)
        require(
            accessor.get("type") == expected and not accessor.get("sparse"),
            f"accessor {index}",
            "unsupported accessor type or sparse storage",
        )
        formats = {5121: "B", 5123: "H", 5125: "I", 5126: "f"}
        component = accessor["componentType"]
        require(
            type(component) is int and component in components,
            f"accessor {index}",
            "unsupported component type",
        )
        is_normalized = accessor.get("normalized", False)
        require(
            type(is_normalized) is bool and is_normalized == (normalized and component != 5126),
            f"accessor {index}",
            "unsupported normalized component",
        )
        width = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[expected]
        fmt = "<" + formats[component] * width
        size = struct.calcsize(fmt)
        data, view = self.view(accessor["bufferView"])
        stride = view.get("byteStride", size)
        offset, count = accessor.get("byteOffset", 0), accessor["count"]
        require(
            type(count) is int
            and 0 < count <= 4_000_000
            and type(offset) is int
            and offset >= 0
            and type(stride) is int
            and stride >= size
            and offset + (count - 1) * stride + size <= len(data),
            f"accessor {index}",
            "out of bounds",
        )
        if self.lazy_accessors:
            # A binary view and its current row coexist with expanded corners;
            # whole-accessor row/scalar arrays never exist on this path.
            self.budget.allocate(2048, f"accessor {index} view")
            maximum = (255 if component == 5121 else 65535) if accessor.get("normalized") else None
            return AccessorRows(data, offset, stride, count, fmt, maximum)
        # Includes Python row/scalar overhead and normalized conversion copies.
        self.budget.allocate(count * (128 + width * 64), f"accessor {index}")
        values = [list(struct.unpack_from(fmt, data, offset + i * stride)) for i in range(count)]
        if accessor.get("normalized"):
            require(
                component in (5121, 5123), f"accessor {index}", "unsupported normalized component"
            )
            maximum = 255 if component == 5121 else 65535
            values = [[v / maximum for v in row] for row in values]
        return values

    def local(self, node):
        if "matrix" in node:
            require(
                not any(k in node for k in ("translation", "rotation", "scale")),
                "node",
                "matrix and TRS conflict",
            )
            values = vector(node["matrix"], 16, "node matrix")
            return matrix(
                [values[col * 4 + row] for row in range(4) for col in range(4)], "node matrix"
            )
        translation = vector(node.get("translation", [0, 0, 0]), 3, "node translation")
        scale = vector(node.get("scale", [1, 1, 1]), 3, "node scale")
        x, y, z, w = vector(node.get("rotation", [0, 0, 0, 1]), 4, "node rotation")
        require(
            abs(x * x + y * y + z * z + w * w - 1) < 1e-5,
            "node rotation",
            "quaternion is not unit length",
        )
        rotation = [
            1 - 2 * (y * y + z * z),
            2 * (x * y - z * w),
            2 * (x * z + y * w),
            0,
            2 * (x * y + z * w),
            1 - 2 * (x * x + z * z),
            2 * (y * z - x * w),
            0,
            2 * (x * z - y * w),
            2 * (y * z + x * w),
            1 - 2 * (x * x + y * y),
            0,
            0,
            0,
            0,
            1,
        ]
        for row in range(3):
            for col in range(3):
                rotation[row * 4 + col] *= scale[col]
            rotation[row * 4 + 3] = translation[row]
        return matrix(rotation, "node TRS")

    def scene(self, selected=None, *, allow_missing_attributes=False):
        """Read validated triangles; donor previews may display absent UVs/normals.

        The converter keeps its strict default. Preview placeholders never change the
        source GLB, and the donor report separately records missing source attributes.
        All graph, topology, skin and budget checks apply in either mode.
        """
        nodes = self.doc.get("nodes", [])
        require(len(nodes) <= MAX_NODES, "nodes", "node work budget exceeded")
        material_names = self.material_names()
        worlds = {}
        active = set()

        def visit(index, parent, depth=0):
            require(depth < MAX_DEPTH, "node", "traversal depth exceeded")
            require(type(index) is int and 0 <= index < len(nodes), "node", "invalid node index")
            require(
                index not in active and index not in worlds,
                f"node {index}",
                "cycle or shared parent",
            )
            active.add(index)
            self.budget.allocate(1024, f"node {index}")
            node = nodes[index]
            worlds[index] = matrix(multiply(parent, self.local(node)), f"node {index} world")
            for child in node.get("children", []):
                visit(child, worlds[index], depth + 1)
            active.remove(index)

        scene = self.item("scenes", self.doc.get("scene", 0))
        for index in scene["nodes"]:
            visit(index, identity())
        objects = []
        seen = set()
        primitive_work = 0
        for index, transform in worlds.items():
            node = nodes[index]
            if "mesh" not in node:
                continue
            label = node.get("name", f"node_{index}")
            if selected is not None and label not in selected:
                continue
            require(label not in seen, label, "ambiguous object name")
            seen.add(label)
            require(
                not node.get("extensions") and not node.get("weights"),
                label,
                "unsupported node inputs",
            )
            mesh = self.item("meshes", node["mesh"])
            require(not mesh.get("weights"), label, "morph weights unsupported")
            for batch_index, primitive in enumerate(mesh["primitives"]):
                context = f"object {label}, primitive {batch_index}"
                primitive_work += 1
                require(primitive_work <= MAX_PRIMITIVES, context, "primitive work budget exceeded")
                require(
                    primitive.get("mode", 4) == 4
                    and not primitive.get("targets")
                    and not primitive.get("extensions"),
                    context,
                    "only uncompressed triangles supported",
                )
                attributes = primitive["attributes"]
                require(
                    set(attributes)
                    <= {"POSITION", "NORMAL", "TEXCOORD_0", "JOINTS_0", "WEIGHTS_0"},
                    context,
                    "unsupported vertex inputs (including extra skin weights)",
                )
                require(
                    {"POSITION", "NORMAL", "TEXCOORD_0"} <= attributes.keys()
                    or (allow_missing_attributes and "POSITION" in attributes),
                    context,
                    "position, normal and UV required",
                )
                corner_accessor = primitive.get("indices", attributes["POSITION"])
                corner_count = self.item("accessors", corner_accessor)["count"]
                require(
                    type(corner_count) is int and corner_count > 0,
                    context,
                    "invalid triangle indices",
                )
                self.budget.corners(corner_count, context)
                positions = self.accessor(attributes["POSITION"], "VEC3")
                normals = self.accessor(attributes["NORMAL"], "VEC3") if "NORMAL" in attributes else None
                uvs = (
                    self.accessor(attributes["TEXCOORD_0"], "VEC2", (5121, 5123, 5126), True)
                    if "TEXCOORD_0" in attributes else None
                )
                weights = [[] for _ in positions]
                if "skin" in node:
                    require(
                        {"JOINTS_0", "WEIGHTS_0"} <= attributes.keys(),
                        context,
                        "missing skin weights",
                    )
                    skin = self.item("skins", node["skin"])
                    require(not skin.get("extensions"), context, "skin extensions unsupported")
                    joint_nodes = skin["joints"]
                    require(
                        isinstance(joint_nodes, list) and 0 < len(joint_nodes) <= MAX_NODES,
                        context,
                        "invalid skin joints",
                    )
                    for joint in joint_nodes:
                        require(
                            type(joint) is int and joint in worlds,
                            context,
                            "skin joint outside scene",
                        )
                    require(
                        len(set(joint_nodes)) == len(joint_nodes), context, "duplicate skin joint"
                    )
                    if "skeleton" in skin:
                        require(
                            type(skin["skeleton"]) is int and skin["skeleton"] in worlds,
                            context,
                            "skin skeleton outside scene",
                        )
                    joints = self.accessor(attributes["JOINTS_0"], "VEC4", (5121, 5123))
                    influences = self.accessor(
                        attributes["WEIGHTS_0"], "VEC4", (5121, 5123, 5126), True
                    )
                    require(
                        len(joints) == len(influences) == len(positions),
                        context,
                        "skin count mismatch",
                    )
                    binds = (
                        self.accessor(skin["inverseBindMatrices"], "MAT4")
                        if "inverseBindMatrices" in skin
                        else [identity()] * len(joint_nodes)
                    )
                    require(len(binds) >= len(joint_nodes), context, "inverse bind count mismatch")
                    binds = [
                        matrix(
                            [bind[c * 4 + r] for r in range(4) for c in range(4)],
                            f"{context}, inverse bind {i}",
                        )
                        for i, bind in enumerate(binds)
                    ]
                    # glTF ignores the mesh node transform for skins. This importer
                    # accepts rest geometry only: each joint * inverse bind must
                    # cancel, including the specified identity default for binds.
                    for joint, bind in zip(joint_nodes, binds):
                        actual = multiply(worlds[joint], bind)
                        require(
                            all(
                                math.isfinite(a) and abs(a - b) < 1e-3
                                for a, b in zip(actual, identity())
                            ),
                            context,
                            "posed/inconsistent skin bind matrices; export rest pose",
                        )
                    transform = identity()
                    for vertex, (indices, amounts) in enumerate(zip(joints, influences)):
                        for joint, amount in zip(indices, amounts):
                            require(
                                type(joint) is int and 0 <= joint < len(skin["joints"]),
                                context,
                                "invalid skin joint",
                            )
                            if amount != 0:
                                weights[vertex].append(
                                    [nodes[skin["joints"][joint]].get("name", ""), amount]
                                )
                else:
                    require(
                        "JOINTS_0" not in attributes and "WEIGHTS_0" not in attributes,
                        context,
                        "weights without skin",
                    )
                require(
                    (normals is None or len(positions) == len(normals))
                    and (uvs is None or len(positions) == len(uvs)), context, "attribute count mismatch"
                )
                indices = (
                    [
                        r[0]
                        for r in self.accessor(primitive["indices"], "SCALAR", (5121, 5123, 5125))
                    ]
                    if "indices" in primitive
                    else list(range(len(positions)))
                )
                require(
                    len(indices) % 3 == 0
                    and all(type(i) is int and 0 <= i < len(positions) for i in indices),
                    context,
                    "invalid triangle indices",
                )
                if "material" in primitive:
                    self.item("materials", primitive["material"])
                    material_name = material_names[primitive["material"]]
                else:
                    require(allow_missing_attributes, context, "material required")
                    material_name = "unassigned"
                vertices = []
                determinant = (
                    transform[0] * (transform[5] * transform[10] - transform[6] * transform[9])
                    - transform[1] * (transform[4] * transform[10] - transform[6] * transform[8])
                    + transform[2] * (transform[4] * transform[9] - transform[5] * transform[8])
                )
                if determinant < 0:
                    indices = [
                        i
                        for offset in range(0, len(indices), 3)
                        for i in (indices[offset], indices[offset + 2], indices[offset + 1])
                    ]
                for corner_index, vertex in enumerate(indices):
                    uv = vector(uvs[vertex], 2, context) if uvs is not None else [0.0, 0.0]
                    if normals is not None:
                        vertex_normal = vector(normals[vertex], 3, context)
                    else:
                        first = corner_index - corner_index % 3
                        a, b, c = [vector(positions[i], 3, context) for i in indices[first:first + 3]]
                        ab = [b[i] - a[i] for i in range(3)]
                        ac = [c[i] - a[i] for i in range(3)]
                        vertex_normal = [ab[1]*ac[2] - ab[2]*ac[1],
                                         ab[2]*ac[0] - ab[0]*ac[2],
                                         ab[0]*ac[1] - ab[1]*ac[0]]
                        if determinant < 0:
                            # Indices were flipped for negative-determinant mirroring, and
                            # normal() applies the inverse-transpose (which already reflects).
                            vertex_normal = [-c for c in vertex_normal]
                    # glTF images start at the top; native/Blender UVs start below.
                    uv[1] = 1 - uv[1]
                    vertices.append(
                        {
                            "position": point(transform, vector(positions[vertex], 3, context)),
                            "normal": normal(
                                transform, vertex_normal, context
                            ),
                            "uv": uv,
                            "weights": weights[vertex],
                        }
                    )
                objects.append({"name": label, "material": material_name, "vertices": vertices})
        if selected is not None:
            require(
                set(selected) == seen,
                "GLB objects",
                f"missing objects: {sorted(set(selected) - seen)}",
            )
        return {"version": 1, "objects": objects}

    def markers(self, label):
        """World translations of every node named `label`, in traversal order.

        Markers are plain nodes, such as the cockpit converter's cockpit_eye; the caller
        decides what more than one means.
        """
        nodes = self.doc.get("nodes", [])
        require(len(nodes) <= MAX_NODES, "nodes", "node work budget exceeded")
        found = []
        active = set()

        def visit(index, parent, depth=0):
            require(depth < MAX_DEPTH, "node", "traversal depth exceeded")
            require(type(index) is int and 0 <= index < len(nodes), "node", "invalid node index")
            require(index not in active, f"node {index}", "cycle or shared parent")
            active.add(index)
            world = matrix(multiply(parent, self.local(nodes[index])), f"node {index} world")
            if nodes[index].get("name") == label:
                found.append([world[3], world[7], world[11]])
            for child in nodes[index].get("children", []):
                visit(child, world, depth + 1)
            active.remove(index)

        for index in self.item("scenes", self.doc.get("scene", 0))["nodes"]:
            visit(index, identity())
        return found

    def material_names(self):
        names = [
            m.get("name", f"material_{i}") for i, m in enumerate(self.doc.get("materials", []))
        ]
        require(all(isinstance(n, str) and n for n in names), "materials", "invalid material name")
        require(len(names) == len(set(names)), "materials", "duplicate resolved material name")
        return names

    def base_color(self, material_name):
        materials = [
            m
            for m, name in zip(self.doc.get("materials", []), self.material_names())
            if name == material_name
        ]
        require(len(materials) == 1, f"material {material_name}", "missing or ambiguous material")
        material = materials[0]
        fields(
            material,
            [],
            ["name", "pbrMetallicRoughness", "alphaMode", "doubleSided"],
            material_name,
        )
        require(material.get("alphaMode", "OPAQUE") == "OPAQUE", material_name, "alpha unsupported")
        pbr = material.get("pbrMetallicRoughness", {})
        fields(
            pbr,
            [],
            ["baseColorTexture", "baseColorFactor", "metallicFactor", "roughnessFactor"],
            material_name,
        )
        factor = vector(pbr.get("baseColorFactor", [1, 1, 1, 1]), 4, material_name)
        require(
            factor[3] == 1 and all(0 <= v <= 1 for v in factor),
            material_name,
            "unsupported color/alpha",
        )
        if "baseColorTexture" not in pbr:
            return None, factor[:3]
        texture = pbr["baseColorTexture"]
        fields(texture, ["index"], ["texCoord"], material_name)
        require(texture.get("texCoord", 0) == 0, material_name, "only UV0 supported")
        texture = self.item("textures", texture["index"])
        require(not texture.get("extensions"), material_name, "texture extensions unsupported")
        sampler = self.item("samplers", texture["sampler"]) if "sampler" in texture else {}
        require(
            sampler.get("wrapS", 10497) == sampler.get("wrapT", 10497) == 10497,
            material_name,
            "only repeating textures supported",
        )
        image = self.item("images", texture["source"])
        require(
            "uri" not in image and image.get("mimeType") in ("image/png", "image/jpeg"),
            material_name,
            "only embedded PNG/JPEG supported",
        )
        return io.BytesIO(self.view(image["bufferView"])[0]), factor[:3]
