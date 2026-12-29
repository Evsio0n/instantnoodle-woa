/* SPDX-License-Identifier: MIT */
//  large Windows icons disappear with Adreno.
// Reconstruct the 2D boundary and its coverage
// fringe with bounded tangent lengths. No shader input is read from disk.
cbuffer Canvas : register(b0) { float4 pixelToClip; };
cbuffer Runs : register(b1) { float4 run[250]; };
Buffer<int> indices : register(t0);
Buffer<uint2> polygon : register(t1);

struct Vertex {
    uint vertex : POSITION;
    uint interior : INTERIOR_OFFSET;
    uint border : BOUNDARY_VERTEX_TYPE;
    float2 origin : TRANSFORM_OFFSET;
    uint first : GLYPH_START_VERTEX;
    uint strip : SEQUENTIAL_START_VERTEX;
    uint indexOffset : INDEXED_START_INDEX;
    uint fill : INSTANCE_TYPE;
    uint paint : CONSTANT_DATA_INDEX;
};
struct Coverage {
    float4 position : SV_Position;
    //  Compare output precision independently.
#ifdef OP8_LOW
    min10float4 tint : COLOR;
#else
    float4 tint : COLOR;
#endif
};
float2 unitDirection(float2 v) {
    //  degenerate edges are discarded by rasterization.
#ifdef OP8_KEEP_DEGENERATES
    return normalize(v);
#else
    return v * rsqrt(max(dot(v,v),1.0e-12f));
#endif
}
float2 rightNormal(float2 v) {
    return unitDirection(float2(v.y,-v.x));
}
float2 mapVector(float4 m,float2 v) {
    return m.xy * v.x + m.zw * v.y;
}
Coverage main(Vertex v) {
    uint kind = v.fill ? 0 : v.border;
    uint entry = v.fill ? v.interior : v.vertex;
    uint p = v.first;
#ifdef OP8_FLAT
    uint ix=indices[v.indexOffset+entry];
    p+=kind==0 ? ix : (v.strip+entry);
#elif defined(OP8_MASK)
    uint useIndex=uint(kind==0);
    uint seq=v.strip+entry;
    uint ix=indices[v.indexOffset+entry];
    p+=seq+useIndex*(ix-seq);
#else
    if (kind == 0) p += indices[v.indexOffset + entry];
    else p += v.strip + entry;
#endif

    float2 previous = float2(polygon[p-1]) * 0.125;
    float2 center = float2(polygon[p]) * 0.125;
    float2 next = float2(polygon[p+1]) * 0.125;
    bool seam = all(previous == center);
    float2 edge = rightNormal(next-center);
    float4 paint = run[v.paint];
    float4 m = run[v.paint+1];
    float2 vertexXY = center;
    float2 normal = edge;
    float4 ink = 0.0;
    bool outside = kind > 1;
    bool offsetVertex = true;
    if (!outside) {
        normal = -(edge + rightNormal(center-previous));
        if ((kind==0 && seam) || dot(normal,normal)<0.0001) offsetVertex=false;
        ink = float4(paint.xyz,1.0);
    } else if (kind==3) {
        vertexXY=next;
    }

    float2 xy = v.origin + mapVector(m,vertexXY);
    if(offsetVertex) xy += paint.w * unitDirection(mapVector(m,normal));
    Coverage result;
    result.position = float4(xy * pixelToClip.xz + pixelToClip.yw,0.5,1.0);
    //  Degenerate boundary triangles must be
    // dropped, not clipped against a finite position behind the viewport.
    if(outside && seam) result.position = asfloat(0xffffffffu);
#ifdef OP8_LOW
    result.tint = (min10float4)ink;
#else
    result.tint = ink;
#endif
    return result;
}
