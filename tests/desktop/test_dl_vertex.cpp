// test_dl_vertex.cpp -- unit checks for the portable DL
// vertex builder (backends/common/fusion_dl_vertex.hpp),
// against the same expectations as
// tests/webgpu/test_webgpu.mjs (the JS builder), so the two
// implementations cannot drift silently.
#include <math.h>
#include <stdio.h>
#include <string>
#include <vector>

#include "../../backends/common/fusion_dl_vertex.hpp"

using namespace fusion_dl;

static int fails = 0;
static void ok(const char *name, bool cond) {
    printf("%s %s\n", cond ? "ok  " : "FAIL", name);
    if (!cond) fails++;
}

int main() {
    std::vector<Command> commands(3);
    commands[0].kind = 0;
    commands[0].x = 8; commands[0].y = 8;
    commands[0].w = 32; commands[0].h = 32;
    commands[0].radius = 4;
    commands[0].color = 0xFF0000FFLL;
    commands[0].color2 = 0x0000FFFFLL;
    commands[0].alpha = 255;
    commands[0].clip_w = 128; commands[0].clip_h = 128;
    commands[1].kind = 4;
    commands[1].x = 88; commands[1].y = 56;
    commands[1].w = 32; commands[1].h = 32;
    commands[1].radius = 6;
    commands[1].color = 0x000000FFLL;
    commands[1].color2 = 0x000000FFLL;
    commands[1].alpha = 204;
    commands[1].seed = 8;
    commands[1].clip_w = 128; commands[1].clip_h = 128;
    commands[2].kind = 5;
    commands[2].x = 8; commands[2].y = 56;
    commands[2].w = 32; commands[2].h = 32;
    commands[2].color = 0xFFFFFFFFLL;
    commands[2].color2 = 0xFFFFFFFFLL;
    commands[2].alpha = 255;
    commands[2].seed = -2;
    commands[2].clip_w = 128; commands[2].clip_h = 128;

    std::vector<Vertex> verts;
    std::vector<long long> seeds;
    std::string error;
    ok("build", build_vertices(kDlVersion, commands, &verts, &seeds,
                               &error));
    ok("vertex count", verts.size() == 3 * 6);
    ok("rect first vertex pos", verts[0].x == 8 && verts[0].y == 8);
    ok("rect colour unpack",
       verts[0].r == 1 && verts[0].g == 0 && verts[0].a == 1);
    ok("rect misc", verts[0].radius == 4 && verts[0].kind == 0 &&
                        verts[0].seed == 0);
    ok("shadow quad grown by blur+1",
       verts[6].x == 88 - 9 && verts[6].y == 56 - 9);
    ok("shadow alpha", fabsf(verts[6].a - 0.8f) < 1e-6f);
    ok("image seeds", seeds.size() == 3 && seeds[0] == -4 &&
                          seeds[1] == -4 && seeds[2] == -2);
    std::vector<Segment> segs = image_segments(seeds);
    ok("segments", segs.size() == 2 && segs[0].first_cmd == 0 &&
                       segs[0].end_cmd == 2 &&
                       segs[0].image_seed == -4 &&
                       segs[1].first_cmd == 2 && segs[1].end_cmd == 3 &&
                       segs[1].image_seed == -2);

    ok("version mismatch refused",
       !build_vertices(1, commands, &verts, &seeds, &error) &&
           error.find("unsupported DL version 1") != std::string::npos);
    commands[0].kind = 9;
    ok("unknown kind refused",
       !build_vertices(kDlVersion, commands, &verts, &seeds, &error) &&
           error.find("unknown DL kind 9") != std::string::npos);
    ok("no partial verts on refusal", verts.empty() && seeds.empty());

    if (fails) {
        printf("DL VERTEX FAIL %d\n", fails);
        return 1;
    }
    printf("DL VERTEX OK\n");
    return 0;
}
