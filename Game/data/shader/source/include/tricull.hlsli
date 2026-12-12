bool clusterTriangleSurvives(float4 clip0, float4 clip1, float4 clip2, uint cullEnable)
{
    if(clip0.w <= 0.0f || clip1.w <= 0.0f || clip2.w <= 0.0f)
    {
        return true;
    }

    float4 clip[3] = { clip0, clip1, clip2 };

    float2 s[3];
    for(uint j = 0; j < 3; ++j)
    {
        float2 ndc = clip[j].xy / clip[j].w;
        s[j] = float2((ndc.x * 0.5f + 0.5f) * screenWidth, (0.5f - ndc.y * 0.5f) * screenHeight);
    }

    float area2 = (s[1].x - s[0].x) * (s[2].y - s[0].y) - (s[2].x - s[0].x) * (s[1].y - s[0].y);

    bool backFacing = area2 >= 0.0f;

    float minX = min(s[0].x, min(s[1].x, s[2].x));
    float maxX = max(s[0].x, max(s[1].x, s[2].x));
    float minY = min(s[0].y, min(s[1].y, s[2].y));
    float maxY = max(s[0].y, max(s[1].y, s[2].y));

    bool subPixel = (ceil(minX - 0.5f) > floor(maxX - 0.5f)) || (ceil(minY - 0.5f) > floor(maxY - 0.5f));

    return (cullEnable == 0) ? true : (!backFacing && !subPixel);
}
