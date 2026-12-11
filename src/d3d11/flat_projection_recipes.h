#pragma once
#include "flat_projection_runtime.h"
#include "flat_deferred_camera.h"
#include "engine_velocity_families.h"
#include "flat_inert_pairs.h"

namespace edvr {
// Exact-bytecode recipes, not authorization to jitter a frame. The runtime
// must additionally prove target/camera ownership and complete frame coverage.
// PS companions can contain further consumers: unknown draws remain explicit.
struct FlatProjectionRecipes {
    FlatProjectionRuntimeRequest requests[3]{};
    uint32_t count = 0;
    void add(FlatProjectionStage stage, UINT slot, FlatProjectionPatchLayout layout, uint32_t row) {
        auto& request = requests[count++]; request.stage = stage; request.slot = slot;
        request.patchCount = 1; request.patches[0] = {layout, row * 16, {}};
    }
};
// flatProjectionDrawUnchanged (the verified inert pairs) lives in flat_inert_pairs.h, which the
// runtime model shares without the D3D headers this file needs.
// The empty set, copied rather than constructed: the requests' patches have member initializers, so
// constructing a set runs a constructor for each of its 24 patches, on every scene draw that asks.
// The copy is a plain 1 KB memcpy with the same zero bytes.
inline const FlatProjectionRecipes kFlatProjectionNoRecipes{};
inline FlatProjectionRecipes flatProjectionDrawRecipes(uint64_t vs, uint64_t ps) {
    FlatProjectionRecipes result = kFlatProjectionNoRecipes;
    using S = FlatProjectionStage; using L = FlatProjectionPatchLayout;
    if (engine_velocity_family::supportedPair(vs,ps) || vs == 0x06DFDD62A0DF8791ull || vs == 0x8176C9726939E516ull)
        result.add(S::Vertex,1,L::ForwardColumns,269);
    else switch (vs) {
    case 0x29A981F1A8AC3462ull: case 0x0EE43D81E394E70Cull: case 0x0465548F9DE478A3ull:
    case 0x1F3AD1584D7FA3C8ull: case 0x4D516EF05C68FFA5ull: case 0x8BD7C37ABCEE7E45ull:
    case 0x65A104DD004F56B8ull:
        result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case kFlatDeferredHdrVs:
        result.add(S::Vertex,kFlatDeferredCameraSlot,L::ForwardDp4,kFlatDeferredCameraFirstRow);
        result.requests[0].patchCount = 2;
        result.requests[0].patches[1] = {L::InverseUvRay,kFlatDeferredInverseFirstRow*16,{}}; break;
    case 0xF8FA801F2CB1E27Cull: result.add(S::Vertex,2,L::InverseClip,11); break;
    case 0x5453D19B6D362364ull:
        if (ps == 0xF321711CF47EB970ull) result.add(S::Vertex,2,L::ForwardColumns,6); break;
    case 0xA2C2D5510BF1926Dull:
        if (ps == 0x3AD8AABF289A1D8Eull) result.add(S::Vertex,2,L::ForwardColumns,7); break;
    case 0x9B34C331902DC1EDull:
        if (ps == 0x3B3433E4FEBBC37Bull) result.add(S::Vertex,2,L::ForwardColumns,8); break;
    default: break;
    }
    // Additional exact companions observed in the Epic f1ea02fe flight.
    // The VS bytecode confirms both the starting row and multiplication
    // convention; no VS-only fallback admits an unobserved material.
    if (result.count == 0) switch (vs) {
    // b1[269..272]: scalar-weighted rows accumulated into clip position.
    case 0x1393C4A69E90B3F7ull: if (ps == 0x0082491602416C98ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x2778CA603B194DB9ull: if (ps == 0xD6EF0CB9E2044EFFull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xB959D660CFF69FDFull: if (ps == 0x634A942BBE49F2BDull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x56D0BD460CE63F9Eull: if (ps == 0xFFBB944B34245482ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x08833A899C67111Cull: if (ps == 0x944BDEB58BDCDF10ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x01BC4D64051EFDEFull: if (ps == 0x5DB94CE9F5F9596Full) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x78851FEC3D9213EDull:
        if (ps == 0x35CF635E6F1042DDull || ps == 0x518F0A13A60E2818ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x36BA73EB9B415820ull:
        if (ps == 0x17CF91951A23D316ull || ps == 0x85924DC8A6074C7Cull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x546890AFBE934D6Full: if (ps == 0xBFD75730622BB17Cull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x31CB1843F539317Aull: if (ps == 0x06332CA168B6DA63ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xA939F527831BDC9Bull: if (ps == 0x06332CA168B6DA63ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x0A190932D6A6975Bull: if (ps == 0x5BCB6B95BE7C0700ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x1F148B1E2B0E3584ull: if (ps == 0x97DBC87FCAA429C4ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xD82FF0374080640Dull: if (ps == 0xC5A5C7E8216CB9AFull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xFCA0A99B141D833Aull: if (ps == 0xB2DE0A41A4C2B4F5ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x3D65AFC3F6AB048Aull: if (ps == 0xC5A5C7E8216CB9AFull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x9B5E70DC18A70C28ull: if (ps == 0x17D38FAC3280DC85ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x8F0406C30FE7F2DCull:
        if (ps == 0xF98A4172A82672DDull || ps == 0xE6E29EE4A860F7BEull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x5FE3BC280DFEFE15ull: if (ps == 0x785E3419173BCDBDull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    // b0[4..7] and b2[10..13]: four dot products form clip xyzw.
    case 0x3424B5F5874AD629ull: if (ps == 0xBD801F2FB02522EBull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x69791899DF4B9F7Eull: if (ps == 0x494506A63091DF8Cull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xE904D334BC8B11EAull: if (ps == 0x095030F27D2C362Aull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xB7790CBFC6554097ull: if (ps == 0x8DEF46452FA459F5ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x9A80F437CC6C9D3Cull: if (ps == 0xA2965EC2931A39C8ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    // The same cockpit holo panels with Elite's Disable GUI effects on (holo_material.h). Disassembled from the Frontier shader
    // dump of 2026-10-01: the VS writes SV_POSITION with the stock VS's idiom, `dp4 o2.x..w, cb0[4..7].xyzw, r0` at instructions
    // 98..101 (the stock VS: o5 at 118..121; both declare CB0[12]), and the view-space TEXCOORD6 from cb0[9..11]. The PS reads
    // TEXCOORD0 and TEXCOORD6 only: no SV_Position, no depth, no clip row (its CB1 reads are the shadow cascades, 298..326). The
    // companion is exact: log 135211 draws this VS 127 times, each with this PS, and this PS with no other VS.
    case 0x1989E6D3B405FDE0ull: if (ps == 0xEAB8A1C95A13FFBEull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x0357BBB2DEE43C1Full: if (ps == 0x81812EF97FB4A361ull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0x8289669D93A18C1Dull: if (ps == 0xC6E6E419DA9F6FADull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0x963B52C73B4143ACull: if (ps == 0x50364C9D994141D5ull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    // b2[6..9] and [7..10]: clip is a scalar-weighted row sum.
    case 0xDF3503CD07F9B10Cull:
        if (ps == 0x8C08EB252B0F6095ull || ps == 0x76BF170A625F18E3ull ||
            ps == 0x02CC981DF36257C3ull) result.add(S::Vertex,2,L::ForwardColumns,6); break;
    case 0xB932058F26B76691ull: if (ps == 0x65861AC394D51526ull) result.add(S::Vertex,2,L::ForwardColumns,6); break;
    case 0x9611A454527F7FEBull: if (ps == 0x1E1C49DC51C0E509ull) result.add(S::Vertex,2,L::ForwardColumns,7); break;
    default: break;
    }
    // Epic ce715126, 2026-09-24: exact companions in the scene draw audit.
    // These offsets follow the instructions that write SV_Position, not other
    // view-space varyings. A PS screen/depth lookup alone is not an inverse
    // projection: none of these PS blobs consumes a patchable inverse matrix.
    if (result.count == 0) switch (vs) {
    // CB1 rows 269..272 are scalar-weighted clip columns, including the
    // depth-only draw with no PS. Local/object transforms before these rows
    // do not require equality with the scene camera.
    case 0x89DD0A0BC175604Aull: if (ps == 0) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x01BC4D64051EFDEFull: if (ps == 0x4C0B48DA485FD229ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x7A0059C9974D8403ull: if (ps == 0xFA7411BF7E4C4088ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xCCA13AFCA326AE80ull: if (ps == 0x8085AE8DD1906CDCull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x9088752DCAD14D45ull: if (ps == 0x8F2036A036B24867ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x479789D0AA4876DFull: if (ps == 0xA80A924286B9BEB2ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x4F5EDD992B016C8Dull: if (ps == 0x2330ACA259E63141ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xF9434D535D23F270ull: if (ps == 0x3BC6B5B66B852BB5ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x655BAD446020636Cull: if (ps == 0x785E3419173BCDBDull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    // Earlier 0150638a pair: Epic F10 now includes the exact CAB... PS.
    // Its CB1[276..278] terms rotate directions; SV_Position remains the
    // VS CB1[269..272] column sum, with no PS inverse projection.
    case 0xB38FE3C0DB06E947ull: if (ps == 0xCAB49794BB439D03ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    // This VS selects between CB1[41..44] and CB1[45..48] before o5
    // (SV_Position); jitter both possible clip matrices atomically.
    case 0x1F17BF54DB6EE407ull:
        if (ps == 0xA75C1DB6562B8CA7ull) {
            result.add(S::Vertex,1,L::ForwardColumns,41);
            result.requests[0].patchCount = 2;
            result.requests[0].patches[1] = {L::ForwardColumns,45*16,{}};
        } break;
    // Four DP4 clip rows; partial-z variants still use rows 4,5,7 for
    // xyw, so the homogeneous xy += jitter*W identity is unchanged.
    case 0xB27B964808BA7FEDull:
        if (ps == 0x8DE1C67BA66D0A1Full || ps == 0x6D0AA6D0845EFA92ull ||
            ps == 0x9FA2623BAFB4585Full) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x41E245D488BFE83Eull: if (ps == 0x6EF82262EB12A037ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x2943865EDBA6E60Dull: if (ps == 0xD3DFF7ED9AD76FB3ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xB83C108DD3EECC4Bull: if (ps == 0x8E88218C7D01FB3Aull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x4A82105E63EEBC33ull: if (ps == 0xDD371C57C9093BB8ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xC0A4BB02264120C5ull: if (ps == 0xEC45FFADDCCA40E1ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x8B44D9063A1E8A39ull: if (ps == 0xB71DF948F4B82D89ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x1A6EE8FA9FE4F7B6ull: if (ps == 0x63ABD86359B57D01ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x381D80284FE236F8ull: if (ps == 0x72BBDA3D4CD3E39Bull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x71DD8B8B09060A81ull: if (ps == 0x2D037A047171BF3Bull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x128798F964672DC3ull: if (ps == 0xC5DF9CC943476289ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xADDFAD4A6ABE2A97ull: if (ps == 0xC49F999F7D3C801Dull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xBA25E5C3C5001497ull: if (ps == 0x6EAA86EFE135B2D4ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    // Billboard VS reads CB0 only at instructions 5-7 for anchor xyw.
    // Its subsequent divide and depth occlusion samples must see the same
    // jittered camera anchor; the final screen quad is intentionally nonlinear.
    case 0xB75A6FF2CA9FA5D6ull: if (ps == 0xCFABD28247E7DA9Eull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    // The direct depthless effect emits o2 = sum(coord * CB2[8..10])
    // + CB2[11], the same column convention at a different offset.
    // EC998602 (Epic 20260927_132414, EDHM chain) is the same radar
    // local-key marker recoloured through EDHM's t120 config tree --
    // colour-only, identical cb row profile, no projection consumer.
    case 0x24214E7C45496BE0ull:
        if (ps == 0x0C8FCDB6A3BECCE6ull || ps == 0xEC998602427115F3ull)
            result.add(S::Vertex,2,L::ForwardColumns,8); break;
    case 0xA1B7CFCD0BE7493Eull: if (ps == 0x2DB678B6B558B604ull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0xCE24A73943632F55ull: if (ps == 0x1F64463B15189104ull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    default: break;
    }
    // Epic 6e9bde74 F10 capture. The first 18 VS blobs below form SV_Position from a
    // scalar-weighted sum of CB1[269..272]. Their exact PS companions do not
    // read those projection rows or a patchable inverse projection. Several
    // read CB1[276..278] for view direction; those rows are not clip matrices.
    if (result.count == 0) switch (vs) {
    case 0xA084ED9D2DBAC4CEull: if (ps == 0xB40B0462256E31C2ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x432C0E037063CB72ull: if (ps == 0x4EBA794D13603735ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x3A1F9455F5460BC6ull: if (ps == 0xBDEC75BB5FD84820ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x9431170286419DBAull: if (ps == 0x249A9F129BD0A4E9ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xBE0937494FCBFB31ull: if (ps == 0x6F6C07795D7C8ACCull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x6E0FF482B7C2FCE6ull: if (ps == 0x85238AB973FAF4F2ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xF7D1124819FB0569ull: if (ps == 0xBE3EA29C554ABFF3ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xDB14AF2F2F33D220ull: if (ps == 0x6B8C26FAC5558C6Cull || ps == 0x04E1EB5F97868490ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x4F35E78BB85BEEF8ull: if (ps == 0x955020BEA565271Eull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x2046C2F60892FFB1ull: if (ps == 0x159BB11A8C0FBC9Bull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xF5096E66B0E96BB4ull: if (ps == 0x5A87AD6A0E752E0Aull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x212A6C03B44A14F0ull:
        if (ps == 0x1B17001A2C27BEBFull || ps == 0x9A664735737E2667ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x546345D9FD8EFEC5ull: if (ps == 0xD0B9213C1F248335ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xD18F501A6F2A6CF1ull: if (ps == 0x92FF8499ED345759ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x89C7E90B3DD97430ull: if (ps == 0x29D8624FD690277Full) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xF082A7D06B1F67DEull: if (ps == 0x130FC0A72CE36CDBull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x6B38CC31B29EB074ull: if (ps == 0xD8C206D4FCE5546Dull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xA0857BBD1D4191AAull: if (ps == 0xB96F0248A2C17B85ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    // Screen quad o3 is copied from input XY. The PS samples scene depth at
    // that coordinate and reconstructs a ray from VS o2. CB1[144,145] are
    // the screen basis and [147].xyz is the adjustable ray origin; row 146
    // and all W components remain intact under InverseScreenRay.
    case 0x41237E1DB6480A4Aull: if (ps == 0x447F4426B84FDA59ull) result.add(S::Vertex,1,L::InverseScreenRay,144); break;
    default: break;
    }
    // Epic 5c78c34d menu capture: complete VS/PS creation blobs. Each PS
    // companion was checked for an additional projection consumer. The
    // clustered material reads CB1[276..278] only for orientation, the
    // deferred lighting PS reconstructs from interpolated rays and depth,
    // the depth/alpha PS samples UV, and the reflective material reads
    // CB1[287..289] only for cube-map direction.
    if (result.count == 0) switch (vs) {
    case 0xFABC4C3582ECC7D8ull: if (ps == 0x3EC912B4E2509CC2ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x0357BBB2DEE43C1Full: if (ps == 0x222188632125D14Bull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0xE262B84818F23EF6ull: if (ps == 0x098C0764D28FC42Cull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x8B44D9063A1E8A39ull: if (ps == 0x5302E343D5A66EADull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    default: break;
    }
    // Epic 85bf7652 automatic capture: the decal VS writes the same
    // CB1[269..272] column sum to SV_Position and the clip-XYW varying
    // used by its PS to sample depth. The PS reconstructs from interpolated
    // world position and view-axis CB1[279], not an inverse projection.
    // The skinned material VS instead writes four CB0[4..7] dot products;
    // its PS consumes only material UVs and orientation CB1[276..278].
    if (result.count == 0) switch (vs) {
    case 0x1A31088E387124E7ull: if (ps == 0xCCEFE0DF627878D7ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x73947D5C6720B7D4ull: if (ps == 0xD18C4A0170526CEDull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    default: break;
    }
    // Epic 85d590e0: projected effect. VS CB0[4..7] feeds both
    // SV_Position and clip XYW used by the PS depth-occlusion sample.
    // The PS compares sampled depth against that unchanged W; it has no
    // projection matrix of its own.
    if (result.count == 0 && vs == 0x2D8263CC54D55398ull && ps == 0x89B662E266E5D73Eull)
        result.add(S::Vertex,0,L::ForwardDp4,4);
    // Epic 22fe85d2: three scene VS variants transform local CB0[9..11]
    // position through CB1[269..272] into SV_Position. The fourth VS
    // instead dots CB0[4..7]. Their PS companions use screen XY only for
    // pixel-grid noise; lighting-direction matrices remain unchanged.
    // A52E's inverse CB2[11..14] ray is identical to F8FA's instructions 0..4;
    // only its exposure varying differs, and the PS companion is the same.
    if (result.count == 0) switch (vs) {
    case 0x753E92EE407A5E9Aull: if (ps == 0xE36CA776858F585Dull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x8EEE713148717129ull: if (ps == 0xEB18B00A332BD15Aull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xE6DB93C0029BF73Bull: if (ps == 0xC8FBD8A982C0729Cull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x9FFA5D5E79F04873ull: if (ps == 0x13803C81BC6CFF56ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xA52ECB960783BB35ull: if (ps == 0x84965D3C050FB01Bull) result.add(S::Vertex,2,L::InverseClip,11); break;
    default: break;
    }
    // Epic ad7607c6 station/hangar/concourse: exact captured companions.
    // Forward VS matrices feed SV_Position; lighting PS variants use world
    // varyings and screen tile indices, with no additional projection matrix.
    // Deferred b2[10..13] volumes carry view position in a perspective varying
    // for the PS depth reconstruction, so only their forward matrix changes.
    // These recipes do not establish target/camera ownership or motion coverage.
    if (result.count == 0) switch (vs) {
    case 0x2778CA603B194DB9ull: if (ps == 0x03D864AE0E759465ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x212BB86FC85AB518ull: if (ps == 0xCD4D7209BD2776EDull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x64082DBBD59D476Eull: if (ps == 0x6855D1919FC5E0C0ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x6879A569958A0AB7ull: if (ps == 0x51EE1F922FD220B0ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xCF53603A63ECE672ull: if (ps == 0xAADD5C4EE282FF70ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x01BC4D64051EFDEFull: if (ps == 0x57FE400BE913432Bull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xB38FE3C0DB06E947ull: if (ps == 0x4E79695C65405FF5ull || ps == 0xEA5221804457099Full) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x680412EBDED19709ull:
        if (ps == 0x302226F2D8C0938Aull || ps == 0x83B49D330B073D9Aull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x35891B1994DFCB4Aull: if (ps == 0x0544F1CC95FD1F12ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x11828D7A3FFACCD2ull: if (ps == 0x2ACC4632020CDEC1ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x24DE25E496342EB8ull: if (ps == 0x1A53D2791C12CE92ull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0x39E6FABB3E793583ull: if (ps == 0xAB7D6E15743E6F8Cull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x97FDA0D073F21306ull: if (ps == 0x3F71C89CA34DF25Bull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x319EF4363FD82C16ull: if (ps == 0xB2DE0A41A4C2B4F5ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x683FD259D160428Aull: if (ps == 0x0A80DFD89B15A05Bull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xB0F72470A44A40D8ull: if (ps == 0x6F3252AB8579C1E3ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    // B403 is also used by an inert VS; this skinned VS still projects.
    case 0x96E5335E27592314ull: if (ps == 0xB403F48CB35D9739ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xF7B16C89F0D913D5ull: if (ps == 0xE41F460D0349AF68ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xB121A79E457669E8ull: if (ps == 0x777BF099CBAA7C50ull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0xA7339D1F8A5AC0D0ull: if (ps == 0xD3891373E13BAD40ull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0x8C40A543ABE88D40ull: if (ps == 0) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x789A1FF276CBA64Eull:
        if (ps == 0x3154942271AD5810ull || ps == 0xFD32C5433BD4C015ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xF824C9CD27C313C0ull: if (ps == 0xB11CD77D729C2AEEull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x98C38D157B844847ull: if (ps == 0xFA7411BF7E4C4088ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    // Fullscreen geometry, but its ray is x*row41 + y*row42 + row43 +
    // row44 before view rotation. Compensate row44.xyz; preserve unused W.
    case 0x7835A7781B08D616ull: if (ps == 0xA06033D8A3015744ull) result.add(S::Vertex,2,L::InverseScreenRay,41); break;
    case 0xA1B7CFCD0BE7493Eull: if (ps == 0x992DE24C01E04A27ull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0xE2DA11C67C3A1DE1ull: if (ps == 0x97078BEF0BABB4E8ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x545C1F5A01ECFA42ull: if (ps == 0x7ECF7C83FD5AD373ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    default: break;
    }
    // Epic 20260927_203919, Caspian Explorer and fleet-carrier scene
    // (reviews/flat-aa-user-log-20260928-030237.md triage): the hull and
    // effect PS companions are colour-only by the established vetting --
    // texture coordinates from varyings or scalar-built grids, cb1 reads
    // only at 61/90/210/227..254 (lighting) and 277..279 (orientation dp3),
    // never the 270..273 clip rows, no depth output. The multi-row-temp
    // verdicts are paint-layer/material blends (cb2 livery/weights), the
    // indexable-temp and resinfo cases are array lighting and atlas-dimension
    // queries. CB0[9..11] local pre-transforms before the 270..273 columns
    // are covered by the ce715126 block's local-transform note.
    // 2026-11-03: the supercruise space dust (vs 9BFC7FD2 with ps DBF17257) and the supercruise bars (vs A47A3315 with ps 869FFF43)
    // join the pairs of this block so the flat UI layer can read their jitter from camera rows (flat_ui_layer.cpp takes them: they
    // blur under the temporal history otherwise). The generic classifier refused both (the dust: vs forward-columns, ps consumer
    // multi-row-temp; the bars: vs unclassified, slice-not-clean), so the draws carried no rows and the adapter would have left every
    // one in the scene as no-camera-rows. Vetted from the shader dumps (edvr_logs\shaders\ps_DBF1725726018F52.dxbc and
    // ps_869FFF43E875906E.dxbc, read with tools\dxbc_disasm.py): the vertex shaders are the same bytecode (the same hash) as the
    // pairs reciped on the same lines, so the projection rows are the ones already established (cb1 269..272 for the dust, cb0
    // 4..7 for the bars). PS 869FFF43 is `o0.xyz = v0.xyz * cb1[90].y; o0.w = v0.w`: colour only. PS DBF17257 reads the cb2
    // material rows, t0 and t1 at varying coordinates, and cb1[61].z and cb1[90].y only -- no SV_Position input, never cb1
    // 270..273, no depth output; its multi-row-temp is the material blend of the cb2 rows, as for the other reviewed
    // multi-row-temp companions of this block.
    // 2026-11-03: the supercruise orbit lines (vs C7FA0C0F with ps 6EEF165A) join them for the same reason. The generic classifier
    // refused the pair (vs not-forward, ps consumer vpos-consumer div-origin), so the draw had no camera rows. Vetted from the vertex
    // bytecode (tools\orbital_width_test\fixtures\vs_922068CF3AB866A7.dxbc) and the pixel dump (ps_6EEF165A350DA30F.dxbc, both read
    // with tools\dxbc_disasm.py): the vertex shader (vs_5_0, one cb, CB1[333]) subtracts cb1[275] from the world position and projects
    // it by the forward columns cb1[269..272] into r2; o2.zw = r2.zw and o2.xy = r2.xy + offset * r2.w, where the offset is a
    // screen-space direction (steered by the view rotation rows cb1[276..278]) times the instance's half-width v1.w times 2 times
    // cb1[332].zw (1/W, 1/H of the target). That offset does not read the jitter, so a jitter carried in rows 269..272 reaches o2
    // unchanged. The pixel shader reads SV_Position.w only (`div r0.x, v1.x, v2.w`, the signed edge distance's perspective divide),
    // never its x or y or the target size, plus cb1[61].z, cb1[90].y, cb2[0..1] and t0 at fixed texels: colour only, no depth
    // output, so a layer of another size takes it as VR's does.
    if (result.count == 0) switch (vs) {
    case 0x922068CF3AB866A7ull: if (ps == 0x6EEF165A350DA30Full) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x72A645B0F8726E57ull:
        if (ps == 0xCB7AF179DF4E6A60ull || ps == 0xDBF1725726018F52ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xB4B0617F15AC05C7ull: if (ps == 0xB72DAB5653AB1636ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xA47A3315FFF5E2E4ull:
        if (ps == 0xC67370DE72E4422Cull || ps == 0x869FFF43E875906Eull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x53B07FFDC5F0794Dull:
        // The decal projective-depth family, exactly as 0A298DE7/D8FCE3CE:
        // the PS divides an exported view-position varying for the depth UV,
        // so the VS projection and the depth pass stay aligned.
        if (ps == 0xEC3AF8F78AC926EFull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xC57D51F9B5CAC21Full: if (ps == 0) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    // F167 consumes only material varyings and static lighting/orientation
    // rows; it has no SV_Position, phased forward rows or inverse camera.
    // The same audited vertex suffix remains B1[269..272] forward columns.
    case 0xE409CC47AB266661ull: if (ps == 0x88D0953403630544ull || ps == 0x812B39C4590E5C01ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    default: break;
    }
    // Epic 20260925_122208 on-foot hangar/concourse (d0898e1b flight). A/B
    // are decal shaders: their PS divides the exported view-position varying
    // for a depth-texture UV, so the VS projection and the depth pass must
    // stay aligned. C is skinned (t38 bone loop) and writes the HDR target;
    // projection is the last step on the world position. D's VS is the
    // multi-UV hull family with a new companion; its PS samples by vertex UV.
    if (result.count == 0) switch (vs) {
    case 0x27C00040F754630Bull: if (ps == 0x73DCE520EC5A6DDFull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x3217EC31A43D73ACull: if (ps == 0x3E405053C3FF29DDull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xD25C297596B6A0D6ull: if (ps == 0x33758387B70944A1ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xA89938EF767C26BEull:
        if (ps == 0xA67821C901672FE2ull || ps == 0x61A9C0A713B726A2ull ||
            ps == 0x818212B5F404C002ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    default: break;
    }
    // Epic 20260925_173622/193443 main-menu hangar under the EDHM chain
    // (d3d11_edhm.dll): mod-patched PS variants of already-mapped VS
    // families. Bytecode review (build/flat-audit-menu): each new PS is
    // colour-only -- CB1[276..278] orientation dp3s, texcoord UVs, or integer
    // pixel-grid reads; none consumes a projection matrix or derives a depth
    // UV from a clip varying. BE02's PS rebuilds position from a view-space
    // varying formed from CB2[2..4], not the patched CB2[10..13]. The EDHM
    // delta adds its t120 lookup table and scalar config reads only.
    if (result.count == 0) switch (vs) {
    case 0xB2652AC486875E77ull: if (ps == 0x19F93A94D2792964ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x2778CA603B194DB9ull: if (ps == 0xAC7319C2ADC03F66ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x7A0059C9974D8403ull: if (ps == 0xCDDFE2157F5654B8ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x0357BBB2DEE43C1Full: if (ps == 0xBE02244365AD810Cull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    default: break;
    }
    // Epic 20260926_054653, all graphics settings maxed (blur/DoF/bloom
    // tiers), stock shaders, no mod-patched bytes. Bytecode review
    // (build/flat-audit-menu): clustered-glass and gobo forward lighting and
    // deferred light passes; vPos appears only as integer cluster-tile or
    // pixel-grid reads; depth arrives via the pixel grid or a view-ray
    // varying formed from CB2[2..4], never the patched rows. 3B0B's
    // projective divides are LIGHT-space gobo projections (cb1[165..172]),
    // not camera rows.
    if (result.count == 0) switch (vs) {
    case 0x546345D9FD8EFEC5ull: if (ps == 0xAFED1D4B087E18A9ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x4F5EDD992B016C8Dull: if (ps == 0xA51D9F0C69EEEBCFull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x24DE25E496342EB8ull: if (ps == 0x3D8442D2FC1DCADDull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    case 0x0357BBB2DEE43C1Full: if (ps == 0x70E6FCA6CF692D2Aull) result.add(S::Vertex,2,L::ForwardDp4,10); break;
    default: break;
    }
    // Epic 20260926_134640 in-flight under the EDHM chain at current settings:
    // mod-patched and settings-tier PS variants of already-mapped VS families,
    // plus one mod-patched VS. Bytecode review (build/flat-audit-menu): every
    // new PS is colour-only against its vetted companion -- identical cb row
    // profiles (lighting rows 227..262, orientation 277..279, direction
    // 297..299; never the clip rows), no depth output, no new textures, and
    // EDHM's t120 reads are literal config/colour indices only. 98B1/BDA2/
    // 4757/3653 are stock tier variants whose single svPos use is the
    // companion's own integer tile divide; A857/A8A8 round svPos to the pixel
    // grid; 62FB is EDHM's HUD recolor tree over the 14-instruction stock
    // glare, sampling t0 at unchanged UV. 7F89 is the EDHM-patched E904 glare
    // VS: the mod's t120 block scales glare size/alpha upstream of position;
    // SV_Position remains the cb0[4..7] dp4 idiom (cb0[9..11] only orients
    // the billboard in view space, a local transform, not a clip consumer).
    if (result.count == 0) switch (vs) {
    case 0xDB14AF2F2F33D220ull: if (ps == 0x98B178C1002F5CBCull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0xF5096E66B0E96BB4ull: if (ps == 0xBDA252C98F57C13Cull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x2046C2F60892FFB1ull: if (ps == 0x4757660E153ACDE9ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x4F35E78BB85BEEF8ull: if (ps == 0x36534E1FE44A2373ull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x8F0406C30FE7F2DCull:
        if (ps == 0xA8570CC2875ECC7Cull || ps == 0xA8A8C196617726EAull) result.add(S::Vertex,1,L::ForwardColumns,269); break;
    case 0x7F894EB5B6BA82A1ull: if (ps == 0x095030F27D2C362Aull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x9A80F437CC6C9D3Cull: if (ps == 0x16F88966C091FC55ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0xB7790CBFC6554097ull: if (ps == 0xB1CA8D8EEF7C886Dull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x1A6EE8FA9FE4F7B6ull: if (ps == 0x62FB9466E5F672F3ull) result.add(S::Vertex,0,L::ForwardDp4,4); break;
    case 0x5453D19B6D362364ull: if (ps == 0x289C3EA6EA3EFAF9ull) result.add(S::Vertex,2,L::ForwardColumns,6); break;
    case 0xB932058F26B76691ull: if (ps == 0x0FAE3495E01DE787ull) result.add(S::Vertex,2,L::ForwardColumns,6); break;
    case 0xDF3503CD07F9B10Cull: if (ps == 0x76BF170A625F18E3ull) result.add(S::Vertex,2,L::ForwardColumns,6); break;
    case 0x9611A454527F7FEBull: if (ps == 0x5270C41523EAF95Aull) result.add(S::Vertex,2,L::ForwardColumns,7); break;
    case 0xA2C2D5510BF1926Dull: if (ps == 0x4F39912FEED610E2ull) result.add(S::Vertex,2,L::ForwardColumns,7); break;
    case 0x9B34C331902DC1EDull: if (ps == 0x9FDA9FAB05B654BDull) result.add(S::Vertex,2,L::ForwardColumns,8); break;
    default: break;
    }
    if (ps == 0x7EAC71963E66C5FEull) result.add(S::Pixel,2,L::InverseScreenRay,1);
    return result;
}
inline FlatProjectionRecipes flatProjectionDispatchRecipes(uint64_t cs, uint32_t width, uint32_t height) {
    FlatProjectionRecipes result;
    // Only these two variants have current Epic depth/HDR association evidence.
    if (cs != 0x5998146D464F5C0Eull && cs != 0xEB0245DE0BB23BB6ull) return result;
    result.add(FlatProjectionStage::Compute,0,FlatProjectionPatchLayout::LightingUvRay,10);
    result.requests[0].patches[0].lighting = {.25f,-.25f,width,height,120,(width+119)/120,(height+119)/120,1};
    return result;
}
} // namespace edvr
