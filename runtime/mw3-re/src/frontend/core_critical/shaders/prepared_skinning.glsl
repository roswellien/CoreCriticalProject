struct SkinBone { vec4 world[3]; vec4 normal[3]; };

void skinVertex(SkinBone bone, inout vec3 position, inout vec3 normal) {
    vec4 p = vec4(position, 1.0);
    position = vec3(dot(bone.world[0], p), dot(bone.world[1], p), dot(bone.world[2], p));
    normal = normalize(vec3(dot(bone.normal[0].xyz, normal),
                            dot(bone.normal[1].xyz, normal),
                            dot(bone.normal[2].xyz, normal)));
}
