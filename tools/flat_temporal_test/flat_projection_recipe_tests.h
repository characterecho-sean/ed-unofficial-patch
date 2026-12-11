#pragma once
#include "../../src/d3d11/flat_projection_recipes.h"
inline int flatProjectionRecipeTests() {
    using namespace edvr;int failures=0;
    auto expect=[&](bool ok,const char* name){if(!ok){std::printf("FAIL: projection recipes %s\n",name);++failures;}};
    const auto deferred=flatProjectionDrawRecipes(0x7E38A6AA1269C901ull,0);
    expect(deferred.count==1 && deferred.requests[0].slot==2 && deferred.requests[0].patchCount==2 &&
        deferred.requests[0].patches[0].layout==FlatProjectionPatchLayout::ForwardDp4 &&
        deferred.requests[0].patches[1].layout==FlatProjectionPatchLayout::InverseUvRay,"deferred forward and inverse travel together");
    expect(flatProjectionDrawRecipes(0xDEF19B035D5EDEDCull,0xCB95394B50D737D6ull).count==0,"view-Z conversion has no projection consumer");
    expect(flatProjectionDrawRecipes(0x5453D19B6D362364ull,0).count==0 &&
        flatProjectionDrawRecipes(0x5453D19B6D362364ull,0xF321711CF47EB970ull).requests[0].patches[0].byteOffset==6*16,"embedded HUD requires captured pair");
    const auto glare=flatProjectionDrawRecipes(0x65A104DD004F56B8ull,0x912477AEF6958379ull);
    expect(glare.count==1 && glare.requests[0].slot==0 && glare.requests[0].patches[0].byteOffset==4*16,"glare leaves viewport and extent constants untouched");
    const auto screen=flatProjectionDrawRecipes(0,0x7EAC71963E66C5FEull);
    expect(screen.count==1 && screen.requests[0].stage==FlatProjectionStage::Pixel && screen.requests[0].slot==2,"screen inverse uses independent pixel binding");
    const auto sky=flatProjectionDrawRecipes(0xF8FA801F2CB1E27Cull,0x84965D3C050FB01Bull);
    expect(sky.count==1 && sky.requests[0].patches[0].layout==FlatProjectionPatchLayout::InverseClip &&
        sky.requests[0].patches[0].byteOffset==11*16,"sky inverse recipe retained");
    struct ObservedPair { uint64_t vs,ps; UINT slot; FlatProjectionPatchLayout layout; uint32_t row; };
    // All 33 projection-bearing unknown pairs in the verified Epic f1ea02fe census.
    const ObservedPair observed[] = {
        {0x1393C4A69E90B3F7ull,0x0082491602416C98ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x2778CA603B194DB9ull,0xD6EF0CB9E2044EFFull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xB959D660CFF69FDFull,0x634A942BBE49F2BDull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x56D0BD460CE63F9Eull,0xFFBB944B34245482ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x08833A899C67111Cull,0x944BDEB58BDCDF10ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x01BC4D64051EFDEFull,0x5DB94CE9F5F9596Full,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x78851FEC3D9213EDull,0x35CF635E6F1042DDull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x78851FEC3D9213EDull,0x518F0A13A60E2818ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x36BA73EB9B415820ull,0x17CF91951A23D316ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x36BA73EB9B415820ull,0x85924DC8A6074C7Cull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x546890AFBE934D6Full,0xBFD75730622BB17Cull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x31CB1843F539317Aull,0x06332CA168B6DA63ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xA939F527831BDC9Bull,0x06332CA168B6DA63ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x0A190932D6A6975Bull,0x5BCB6B95BE7C0700ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x1F148B1E2B0E3584ull,0x97DBC87FCAA429C4ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xD82FF0374080640Dull,0xC5A5C7E8216CB9AFull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xFCA0A99B141D833Aull,0xB2DE0A41A4C2B4F5ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x3D65AFC3F6AB048Aull,0xC5A5C7E8216CB9AFull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x9B5E70DC18A70C28ull,0x17D38FAC3280DC85ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x8F0406C30FE7F2DCull,0xF98A4172A82672DDull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x8F0406C30FE7F2DCull,0xE6E29EE4A860F7BEull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x5FE3BC280DFEFE15ull,0x785E3419173BCDBDull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x3424B5F5874AD629ull,0xBD801F2FB02522EBull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x69791899DF4B9F7Eull,0x494506A63091DF8Cull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xE904D334BC8B11EAull,0x095030F27D2C362Aull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xB7790CBFC6554097ull,0x8DEF46452FA459F5ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x9A80F437CC6C9D3Cull,0xA2965EC2931A39C8ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x0357BBB2DEE43C1Full,0x81812EF97FB4A361ull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0x8289669D93A18C1Dull,0xC6E6E419DA9F6FADull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0x963B52C73B4143ACull,0x50364C9D994141D5ull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0xDF3503CD07F9B10Cull,0x8C08EB252B0F6095ull,2,FlatProjectionPatchLayout::ForwardColumns,6},
        {0xB932058F26B76691ull,0x65861AC394D51526ull,2,FlatProjectionPatchLayout::ForwardColumns,6},
        {0x9611A454527F7FEBull,0x1E1C49DC51C0E509ull,2,FlatProjectionPatchLayout::ForwardColumns,7},
    };
    expect(sizeof(observed)/sizeof(observed[0])==33,"Epic projection pair census size");
    for (const auto& pair : observed) {
        const auto recipe=flatProjectionDrawRecipes(pair.vs,pair.ps);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==pair.slot && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==pair.layout &&
            recipe.requests[0].patches[0].byteOffset==pair.row*16,"Epic exact pair has measured matrix recipe");
        expect(flatProjectionDrawRecipes(pair.vs,pair.ps^1ull).count==0,"unobserved PS companion rejected");
    }
    const uint64_t unchanged[][2] = {
        {0xFC1193AFFC596F74ull,0x258B95AC99520C1Full},
        {0xE8FDC0D92EEBA6D7ull,0x258B95AC99520C1Full},
        {0x53211E8C072CD02Eull,0xB403F48CB35D9739ull},
        {0xCFA91824129ECBBCull,0xFCFAD73924BF45B9ull},
        {0x525D47E3D5E2EFF4ull,0x34E6C6448C83257Cull},
    };
    for (const auto& pair : unchanged) {
        expect(flatProjectionDrawUnchanged(pair[0],pair[1]) &&
            flatProjectionDrawRecipes(pair[0],pair[1]).count==0,"inert Epic pair explicitly unchanged");
        expect(!flatProjectionDrawUnchanged(pair[0],pair[1]^1ull),"inert classification requires exact PS");
    }
    // Complete ce715126 unknown-pair census. F512's missing PS arrived in
    // the 6e9bde74 capture below, and 4361's PS in ad7607c6; CC2B remains unknown.
    const ObservedPair latest[] = {
        {0x89DD0A0BC175604Aull,0,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x01BC4D64051EFDEFull,0x4C0B48DA485FD229ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xCCA13AFCA326AE80ull,0x8085AE8DD1906CDCull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x7A0059C9974D8403ull,0xFA7411BF7E4C4088ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x9088752DCAD14D45ull,0x8F2036A036B24867ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x479789D0AA4876DFull,0xA80A924286B9BEB2ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x4F5EDD992B016C8Dull,0x2330ACA259E63141ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xF9434D535D23F270ull,0x3BC6B5B66B852BB5ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x655BAD446020636Cull,0x785E3419173BCDBDull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xB27B964808BA7FEDull,0x8DE1C67BA66D0A1Full,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xB27B964808BA7FEDull,0x6D0AA6D0845EFA92ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xB27B964808BA7FEDull,0x9FA2623BAFB4585Full,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x41E245D488BFE83Eull,0x6EF82262EB12A037ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x2943865EDBA6E60Dull,0xD3DFF7ED9AD76FB3ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xB83C108DD3EECC4Bull,0x8E88218C7D01FB3Aull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x4A82105E63EEBC33ull,0xDD371C57C9093BB8ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xC0A4BB02264120C5ull,0xEC45FFADDCCA40E1ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x8B44D9063A1E8A39ull,0xB71DF948F4B82D89ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x1A6EE8FA9FE4F7B6ull,0x63ABD86359B57D01ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x381D80284FE236F8ull,0x72BBDA3D4CD3E39Bull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x71DD8B8B09060A81ull,0x2D037A047171BF3Bull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x128798F964672DC3ull,0xC5DF9CC943476289ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xADDFAD4A6ABE2A97ull,0xC49F999F7D3C801Dull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xBA25E5C3C5001497ull,0x6EAA86EFE135B2D4ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xB75A6FF2CA9FA5D6ull,0xCFABD28247E7DA9Eull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x24214E7C45496BE0ull,0x0C8FCDB6A3BECCE6ull,2,FlatProjectionPatchLayout::ForwardColumns,8},
        {0x24214E7C45496BE0ull,0xEC998602427115F3ull,2,FlatProjectionPatchLayout::ForwardColumns,8},
        {0xA1B7CFCD0BE7493Eull,0x2DB678B6B558B604ull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0xCE24A73943632F55ull,0x1F64463B15189104ull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        // Complete menu VS/PS blobs from the Epic 5c78c34d flight.
        {0xFABC4C3582ECC7D8ull,0x3EC912B4E2509CC2ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x0357BBB2DEE43C1Full,0x222188632125D14Bull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0xE262B84818F23EF6ull,0x098C0764D28FC42Cull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x8B44D9063A1E8A39ull,0x5302E343D5A66EADull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        // Complete automatic capture from Epic 85bf7652.
        {0x1A31088E387124E7ull,0xCCEFE0DF627878D7ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x73947D5C6720B7D4ull,0xD18C4A0170526CEDull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        // Projected effect from the subsequent Epic 85d590e0 run.
        {0x2D8263CC54D55398ull,0x89B662E266E5D73Eull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        // Epic 20260927_203919, Caspian Explorer and fleet-carrier scene:
        // colour-only companions verified by bytecode review (clip rows never
        // read; coordinates from varyings/scalar grids; no depth output).
        {0x72A645B0F8726E57ull,0xCB7AF179DF4E6A60ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xB4B0617F15AC05C7ull,0xB72DAB5653AB1636ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xA47A3315FFF5E2E4ull,0xC67370DE72E4422Cull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x212A6C03B44A14F0ull,0x9A664735737E2667ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x53B07FFDC5F0794Dull,0xEC3AF8F78AC926EFull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xC57D51F9B5CAC21Full,0ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xE409CC47AB266661ull,0x88D0953403630544ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xDF3503CD07F9B10Cull,0x02CC981DF36257C3ull,2,FlatProjectionPatchLayout::ForwardColumns,6},
        {0xA89938EF767C26BEull,0x61A9C0A713B726A2ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xA89938EF767C26BEull,0x818212B5F404C002ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        // 2026-11-03: the supercruise space dust and bars pairs the flat UI layer takes (their vertex shaders' other pixel shaders are
        // the 9BFC7FD2/CB7AF179 and A47A3315/C67370DE pairs above): colour-only pixel shaders by the dumps' disassembly, the same
        // vertex shaders (the same hashes), so the same clip spans.
        {0x72A645B0F8726E57ull,0xDBF1725726018F52ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xA47A3315FFF5E2E4ull,0x869FFF43E875906Eull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        // 2026-11-03: the supercruise orbit lines (the vertex shader's one pixel shader: the offset it adds to clip xy is a screen-space
        // direction times 1/W,1/H of the target and never reads the jitter; the pixel shader reads SV_Position.w only), so the jitter in
        // rows 269..272 reaches the rasteriser unchanged.
        {0x922068CF3AB866A7ull,0x6EEF165A350DA30Full,1,FlatProjectionPatchLayout::ForwardColumns,269},
    };
    expect(sizeof(latest)/sizeof(latest[0])==49,"latest supported ordinary pair census size");
    // The orbit lines' vertex shader is keyed by its one pixel shader: none, the bars' and the dust's pixel shaders get no recipe from it.
    expect(flatProjectionDrawRecipes(0x922068CF3AB866A7ull,0ull).count==0 &&
        flatProjectionDrawRecipes(0x922068CF3AB866A7ull,0x869FFF43E875906Eull).count==0 &&
        flatProjectionDrawRecipes(0x922068CF3AB866A7ull,0xDBF1725726018F52ull).count==0 &&
        flatProjectionDrawRecipes(0x922068CF3AB866A7ull,0xC67370DE72E4422Cull).count==0 &&
        flatProjectionDrawRecipes(0x922068CF3AB866A7ull,0xCB7AF179DF4E6A60ull).count==0,
        "the orbit lines' vertex shader names a recipe for its own pixel shader only");
    expect(flatProjectionDrawRecipes(0x72A645B0F8726E57ull,0x6EEF165A350DA30Full).count==0 &&
        flatProjectionDrawRecipes(0xA47A3315FFF5E2E4ull,0x6EEF165A350DA30Full).count==0,
        "the orbit lines' pixel shader gets no recipe from the dust's or the bars' vertex shader");
    FlatProjectionJitter jitter{};
    expect(flatProjectionJitter(.375f,-.25f,1280,720,jitter),"recipe pixel offset constructed");
    for (const auto& pair : latest) {
        const auto recipe=flatProjectionDrawRecipes(pair.vs,pair.ps);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==pair.slot && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==pair.layout &&
            recipe.requests[0].patches[0].byteOffset==pair.row*16,"latest exact pair patches measured clip span");
        expect(flatProjectionDrawRecipes(pair.vs,pair.ps^1ull).count==0,"latest companion identity required");
        // For the exact selected layout, a test point moves by the requested
        // subpixel offset; depth and W stay identical. This tests the algebra
        // that makes each recorded span a projection rather than just a hash.
        if (pair.layout==FlatProjectionPatchLayout::ForwardColumns) {
            float rows[4][4]={{1,0,0,0},{0,1,0,0},{0,0,1,0},{2,-3,4,1}};
            expect(flatJitterForwardColumns(rows,jitter) &&
                std::abs((rows[0][0]*.5f+rows[1][0]*-.25f+rows[2][0]+rows[3][0])-(2.5f+jitter.ndcX))<.00001f &&
                std::abs((rows[0][1]*.5f+rows[1][1]*-.25f+rows[2][1]+rows[3][1])-(-3.25f+jitter.ndcY))<.00001f &&
                rows[3][2]==4 && rows[3][3]==1,"column clip shift preserves depth and W");
        } else {
            float rows[4][4]={{1,0,0,2},{0,1,0,-3},{0,0,1,4},{0,0,0,1}};
            expect(flatJitterForwardDp4(rows,jitter) &&
                std::abs(rows[0][3]-(2+jitter.ndcX))<.00001f &&
                std::abs(rows[1][3]-(-3+jitter.ndcY))<.00001f &&
                rows[2][3]==4 && rows[3][3]==1,"dp4 clip shift preserves depth and W");
        }
    }
    // Decal VS 0C4E instructions 37..45 emit both raster clip XYZW and
    // clip XYW for PS A908 instructions 0..2. Exercise perspective W != 1:
    // both must move by the same pixel offset, without moving clip Z/W.
    float decalRows[4][4]={{2,0,0,.25f},{0,3,0,-.5f},{0,0,1,1},{.5f,-.25f,.125f,2}};
    const float decalPoint[4]={.2f,-.3f,4,1};
    float decalOld[4]{}, decalNew[4]{};
    for (int col=0;col<4;++col)
        for (int row=0;row<4;++row) decalOld[col]+=decalPoint[row]*decalRows[row][col];
    expect(flatJitterForwardColumns(decalRows,jitter),"decal shared clip matrix patched");
    for (int col=0;col<4;++col)
        for (int row=0;row<4;++row) decalNew[col]+=decalPoint[row]*decalRows[row][col];
    const float decalOldUV[2]={.5f*decalOld[0]/decalOld[3]+.5f,-.5f*decalOld[1]/decalOld[3]+.5f};
    const float decalVarying[3]={decalNew[0],decalNew[1],decalNew[3]};
    const float decalDepthUV[2]={.5f*decalVarying[0]/decalVarying[2]+.5f,-.5f*decalVarying[1]/decalVarying[2]+.5f};
    expect(std::abs(decalDepthUV[0]-decalOldUV[0]-jitter.uvX)<.000001f &&
        std::abs(decalDepthUV[1]-decalOldUV[1]-jitter.uvY)<.000001f &&
        std::abs(decalNew[0]/decalNew[3]-decalOld[0]/decalOld[3]-jitter.ndcX)<.000001f &&
        std::abs(decalNew[1]/decalNew[3]-decalOld[1]/decalOld[3]-jitter.ndcY)<.000001f &&
        decalNew[2]==decalOld[2] && decalNew[3]==decalOld[3],
        "decal raster and depth lookup receive identical perspective jitter");
    // Projected effect 2D82 emits CB0 dot-product clip XYW to both raster
    // and PS89B6's depth sampler. Its depth comparison uses W, not Z.
    float effectRows[4][4]={{2,0,0,.5f},{0,3,0,-.25f},{0,0,1,.125f},{.25f,-.5f,1,2}};
    float effectOld[4]{}, effectNew[4]{};
    for (int row=0;row<4;++row)
        for (int col=0;col<4;++col) effectOld[row]+=effectRows[row][col]*decalPoint[col];
    expect(flatJitterForwardDp4(effectRows,jitter),"projected effect clip matrix patched");
    for (int row=0;row<4;++row)
        for (int col=0;col<4;++col) effectNew[row]+=effectRows[row][col]*decalPoint[col];
    // Mirror PS instructions 0..2, including the separate Y flip.
    const float effectOldUV[2]={.5f*effectOld[0]/effectOld[3]+.5f,1-(.5f*effectOld[1]/effectOld[3]+.5f)};
    const float effectDepthUV[2]={.5f*effectNew[0]/effectNew[3]+.5f,1-(.5f*effectNew[1]/effectNew[3]+.5f)};
    expect(std::abs(effectDepthUV[0]-effectOldUV[0]-jitter.uvX)<.000001f &&
        std::abs(effectDepthUV[1]-effectOldUV[1]-jitter.uvY)<.000001f &&
        std::abs(effectNew[0]/effectNew[3]-effectOld[0]/effectOld[3]-jitter.ndcX)<.000001f &&
        std::abs(effectNew[1]/effectNew[3]-effectOld[1]/effectOld[3]-jitter.ndcY)<.000001f &&
        effectNew[2]==effectOld[2] && effectNew[3]==effectOld[3],
        "projected effect raster/depth UV align and depth-occlusion W stays invariant");
    const auto oldCab=flatProjectionDrawRecipes(0xB38FE3C0DB06E947ull,0xCAB49794BB439D03ull);
    expect(oldCab.count==1 && oldCab.requests[0].slot==1 && oldCab.requests[0].patchCount==1 &&
        oldCab.requests[0].patches[0].layout==FlatProjectionPatchLayout::ForwardColumns &&
        oldCab.requests[0].patches[0].byteOffset==269*16 &&
        flatProjectionDrawRecipes(0xB38FE3C0DB06E947ull,0xCAB49794BB439D02ull).count==0,
        "earlier pair admitted after exact Epic CAB pixel blob capture");
    // B75's CB0[4,5,7] is used to project an anchor, then divided before
    // building its occlusion sample centers and nonlinear billboard shape.
    // Test that anchor/centers track jitter and the comparison W is intact;
    // the resulting quad is not promised a uniform screen translation.
    float anchor[4][4]={{2,0,0,0},{0,2,0,0},{0,0,1,0},{0,0,0,2}};
    const float anchorX=4,anchorY=-2,anchorZ=3,anchorW=2;
    expect(flatJitterForwardDp4(anchor,jitter),"billboard anchor matrix patched");
    const float shiftedX=anchor[0][0]*2+anchor[0][3];
    const float shiftedY=anchor[1][1]*-1+anchor[1][3];
    const float shiftedZ=anchor[2][2]*3+anchor[2][3];
    const float shiftedW=anchor[3][3];
    expect(std::abs(shiftedX/shiftedW-anchorX/anchorW-jitter.ndcX)<.00001f &&
        std::abs(shiftedY/shiftedW-anchorY/anchorW-jitter.ndcY)<.00001f &&
        std::abs((.5f+.5f*shiftedX/shiftedW)-(.5f+.5f*anchorX/anchorW)-jitter.uvX)<.00001f &&
        std::abs((.5f+.5f*shiftedY/shiftedW)-(.5f+.5f*anchorY/anchorW)+jitter.uvY)<.00001f &&
        shiftedZ==anchorZ && shiftedW==anchorW,
        "billboard divided anchor and depth sample centers follow jitter with Z/W intact");
    const auto branching=flatProjectionDrawRecipes(0x1F17BF54DB6EE407ull,0xA75C1DB6562B8CA7ull);
    expect(branching.count==1 && branching.requests[0].slot==1 && branching.requests[0].patchCount==2 &&
        branching.requests[0].patches[0].byteOffset==41*16 &&
        branching.requests[0].patches[1].byteOffset==45*16 &&
        branching.requests[0].patches[1].layout==FlatProjectionPatchLayout::ForwardColumns &&
        flatProjectionDrawRecipes(0x1F17BF54DB6EE407ull,0xA75C1DB6562B8CA6ull).count==0,
        "both conditional clip branches patched together");
    for (const auto& patch : branching.requests[0].patches) {
        if (patch.byteOffset!=41*16 && patch.byteOffset!=45*16) continue;
        float branchRows[4][4]={{1,0,0,0},{0,1,0,0},{0,0,1,0},{7,-2,3,1}};
        expect(flatJitterForwardColumns(branchRows,jitter) &&
            std::abs(branchRows[3][0]-(7+jitter.ndcX))<.00001f &&
            std::abs(branchRows[3][1]-(-2+jitter.ndcY))<.00001f &&
            branchRows[3][2]==3 && branchRows[3][3]==1,
            "either conditional clip branch shifts xy and preserves zw");
    }
    const uint64_t unresolved[][2] = {
        {0xCC2BA2E2A927CBD3ull,0x8A7FB2DB7A33279Eull}, // both blobs unavailable
    };
    for (const auto& pair : unresolved)
        expect(flatProjectionDrawRecipes(pair[0],pair[1]).count==0 &&
            !flatProjectionDrawUnchanged(pair[0],pair[1]),"unproven latest pair stays unknown");
    // Epic 6e9bde74: all captured VS blobs below feed SV_Position through
    // CB1[269..272], and their exact PS blobs have no projection/inverse span.
    const uint64_t epic6e9b[][2] = {
        {0xA084ED9D2DBAC4CEull,0xB40B0462256E31C2ull},
        {0x432C0E037063CB72ull,0x4EBA794D13603735ull},
        {0x3A1F9455F5460BC6ull,0xBDEC75BB5FD84820ull},
        {0x9431170286419DBAull,0x249A9F129BD0A4E9ull},
        {0xBE0937494FCBFB31ull,0x6F6C07795D7C8ACCull},
        {0x6E0FF482B7C2FCE6ull,0x85238AB973FAF4F2ull},
        {0xF7D1124819FB0569ull,0xBE3EA29C554ABFF3ull},
        {0xDB14AF2F2F33D220ull,0x6B8C26FAC5558C6Cull},
        {0x4F35E78BB85BEEF8ull,0x955020BEA565271Eull},
        {0x2046C2F60892FFB1ull,0x159BB11A8C0FBC9Bull},
        {0xF5096E66B0E96BB4ull,0x5A87AD6A0E752E0Aull},
        {0x212A6C03B44A14F0ull,0x1B17001A2C27BEBFull},
        {0x546345D9FD8EFEC5ull,0xD0B9213C1F248335ull},
        {0xD18F501A6F2A6CF1ull,0x92FF8499ED345759ull},
        {0x89C7E90B3DD97430ull,0x29D8624FD690277Full},
        {0xF082A7D06B1F67DEull,0x130FC0A72CE36CDBull},
        {0x6B38CC31B29EB074ull,0xD8C206D4FCE5546Dull},
        {0xA0857BBD1D4191AAull,0xB96F0248A2C17B85ull},
    };
    expect(sizeof(epic6e9b)/sizeof(epic6e9b[0])==18,"Epic 6e9b projection pair count");
    for (const auto& pair : epic6e9b) {
        const auto recipe=flatProjectionDrawRecipes(pair[0],pair[1]);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==1 && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==FlatProjectionPatchLayout::ForwardColumns &&
            recipe.requests[0].patches[0].byteOffset==269*16,
            "Epic 6e9b exact pair patches measured SV_Position columns");
        expect(flatProjectionDrawRecipes(pair[0],pair[1]^1ull).count==0,
            "Epic 6e9b companion identity required");
    }
    // Epic 22fe85d2: all five unknown pairs seen after display changes.
    // Only the measured vertex span changes; no pixel binding is requested.
    const ObservedPair epic22fe[] = {
        {0x753E92EE407A5E9Aull,0xE36CA776858F585Dull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x8EEE713148717129ull,0xEB18B00A332BD15Aull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xE6DB93C0029BF73Bull,0xC8FBD8A982C0729Cull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x9FFA5D5E79F04873ull,0x13803C81BC6CFF56ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xA52ECB960783BB35ull,0x84965D3C050FB01Bull,2,FlatProjectionPatchLayout::InverseClip,11},
    };
    for (const auto& pair : epic22fe) {
        const auto recipe=flatProjectionDrawRecipes(pair.vs,pair.ps);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==pair.slot && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==pair.layout &&
            recipe.requests[0].patches[0].byteOffset==pair.row*16,
            "Epic 22fe measured scene or sky projection span");
        expect(flatProjectionDrawRecipes(pair.vs,pair.ps^1ull).count==0 &&
            flatProjectionDrawRecipes(pair.vs,0).count==0 &&
            flatProjectionDrawRecipes(pair.vs^1ull,pair.ps).count==0,
            "Epic 22fe projection requires both captured shader identities");
        expect(!flatProjectionDrawUnchanged(pair.vs,pair.ps),
            "Epic 22fe projection consumer cannot bypass jitter as unchanged");
    }
    // Epic ad7607c6: complete station/hangar/concourse unknown-pair census.
    // The unchanged screen composite is tested separately from these 30.
    const ObservedPair epicStation[] = {
        {0x2778CA603B194DB9ull,0x03D864AE0E759465ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x212BB86FC85AB518ull,0xCD4D7209BD2776EDull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x64082DBBD59D476Eull,0x6855D1919FC5E0C0ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x6879A569958A0AB7ull,0x51EE1F922FD220B0ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xCF53603A63ECE672ull,0xAADD5C4EE282FF70ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x01BC4D64051EFDEFull,0x57FE400BE913432Bull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xB38FE3C0DB06E947ull,0x4E79695C65405FF5ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xB38FE3C0DB06E947ull,0xEA5221804457099Full,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x680412EBDED19709ull,0x302226F2D8C0938Aull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x680412EBDED19709ull,0x83B49D330B073D9Aull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x35891B1994DFCB4Aull,0x0544F1CC95FD1F12ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x11828D7A3FFACCD2ull,0x2ACC4632020CDEC1ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x24DE25E496342EB8ull,0x1A53D2791C12CE92ull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0x39E6FABB3E793583ull,0xAB7D6E15743E6F8Cull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x97FDA0D073F21306ull,0x3F71C89CA34DF25Bull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x319EF4363FD82C16ull,0xB2DE0A41A4C2B4F5ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x683FD259D160428Aull,0x0A80DFD89B15A05Bull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xB0F72470A44A40D8ull,0x6F3252AB8579C1E3ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x96E5335E27592314ull,0xB403F48CB35D9739ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xF7B16C89F0D913D5ull,0xE41F460D0349AF68ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xB121A79E457669E8ull,0x777BF099CBAA7C50ull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0xA7339D1F8A5AC0D0ull,0xD3891373E13BAD40ull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0x8C40A543ABE88D40ull,0x0000000000000000ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x789A1FF276CBA64Eull,0x3154942271AD5810ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x789A1FF276CBA64Eull,0xFD32C5433BD4C015ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xF824C9CD27C313C0ull,0xB11CD77D729C2AEEull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x98C38D157B844847ull,0xFA7411BF7E4C4088ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x7835A7781B08D616ull,0xA06033D8A3015744ull,2,FlatProjectionPatchLayout::InverseScreenRay,41},
        {0xA1B7CFCD0BE7493Eull,0x992DE24C01E04A27ull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0xE2DA11C67C3A1DE1ull,0x97078BEF0BABB4E8ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x545C1F5A01ECFA42ull,0x7ECF7C83FD5AD373ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
    };
    expect(sizeof(epicStation)/sizeof(epicStation[0])==31,
        "station projection census complete");
    for (size_t i=0;i<sizeof(epicStation)/sizeof(epicStation[0]);++i) {
        const auto& pair=epicStation[i];
        const auto recipe=flatProjectionDrawRecipes(pair.vs,pair.ps);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==pair.slot && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==pair.layout &&
            recipe.requests[0].patches[0].byteOffset==pair.row*16,
            "station exact pair patches only the measured vertex matrix span");
        expect(flatProjectionDrawRecipes(pair.vs,pair.ps^1ull).count==0 &&
            flatProjectionDrawRecipes(pair.vs^1ull,pair.ps).count==0,
            "station projection requires both captured shader identities");
        if (pair.ps)
            expect(flatProjectionDrawRecipes(pair.vs,0).count==0,
                "station material recipe does not admit an absent companion");
        expect(!flatProjectionDrawUnchanged(pair.vs,pair.ps),
            "station projected geometry or fullscreen ray cannot bypass jitter");
        for (size_t j=0;j<i;++j)
            expect(pair.vs!=epicStation[j].vs || pair.ps!=epicStation[j].ps,
                "station census has no duplicate exact pairs");
    }
    expect(flatProjectionDrawUnchanged(0xB553BB479B7C0B97ull,0x4699FD1D4843BE5Cull) &&
        flatProjectionDrawRecipes(0xB553BB479B7C0B97ull,0x4699FD1D4843BE5Cull).count==0 &&
        !flatProjectionDrawUnchanged(0xB553BB479B7C0B97ull,0x68ABCB9FEF6CA66Dull) &&
        !flatProjectionDrawUnchanged(0xB553BB479B7C0B96ull,0x4699FD1D4843BE5Cull),
        "station screen composite is unchanged only for its exact pair");
    expect(flatProjectionDrawUnchanged(0x53211E8C072CD02Eull,0xB403F48CB35D9739ull) &&
        !flatProjectionDrawUnchanged(0x96E5335E27592314ull,0xB403F48CB35D9739ull),
        "shared constant-output PS does not make a skinned projected VS inert");
    // Epic 20260925_122208 on-foot hangar/concourse: exact captured pairs,
    // including the skinned HDR draw and the multi-UV hull VS's new companion.
    const ObservedPair epicOnFoot[] = {
        {0x27C00040F754630Bull,0x73DCE520EC5A6DDFull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x3217EC31A43D73ACull,0x3E405053C3FF29DDull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xD25C297596B6A0D6ull,0x33758387B70944A1ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xA89938EF767C26BEull,0xA67821C901672FE2ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
    };
    for (size_t i=0;i<sizeof(epicOnFoot)/sizeof(epicOnFoot[0]);++i) {
        const auto& pair=epicOnFoot[i];
        const auto recipe=flatProjectionDrawRecipes(pair.vs,pair.ps);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==pair.slot && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==pair.layout &&
            recipe.requests[0].patches[0].byteOffset==pair.row*16,
            "on-foot exact pair patches only the measured vertex matrix span");
        expect(flatProjectionDrawRecipes(pair.vs,pair.ps^1ull).count==0 &&
            flatProjectionDrawRecipes(pair.vs^1ull,pair.ps).count==0 &&
            flatProjectionDrawRecipes(pair.vs,0).count==0,
            "on-foot projection requires both captured shader identities");
        expect(!flatProjectionDrawUnchanged(pair.vs,pair.ps),
            "on-foot projected geometry cannot bypass jitter");
        for (size_t j=0;j<i;++j)
            expect(pair.vs!=epicOnFoot[j].vs || pair.ps!=epicOnFoot[j].ps,
                "on-foot census has no duplicate exact pairs");
    }
    // Epic 20260925_173622/193443 main-menu hangar under the EDHM chain
    // (d3d11_edhm.dll): mod-patched PS variants of already-mapped VS
    // families, classified from captured bytecode in build/flat-audit-menu.
    const ObservedPair epicEdhm[] = {
        {0xB2652AC486875E77ull,0x19F93A94D2792964ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x2778CA603B194DB9ull,0xAC7319C2ADC03F66ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x7A0059C9974D8403ull,0xCDDFE2157F5654B8ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x0357BBB2DEE43C1Full,0xBE02244365AD810Cull,2,FlatProjectionPatchLayout::ForwardDp4,10},
    };
    for (size_t i=0;i<sizeof(epicEdhm)/sizeof(epicEdhm[0]);++i) {
        const auto& pair=epicEdhm[i];
        const auto recipe=flatProjectionDrawRecipes(pair.vs,pair.ps);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==pair.slot && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==pair.layout &&
            recipe.requests[0].patches[0].byteOffset==pair.row*16,
            "EDHM-variant exact pair patches only the measured vertex matrix span");
        expect(flatProjectionDrawRecipes(pair.vs,pair.ps^1ull).count==0 &&
            flatProjectionDrawRecipes(pair.vs^1ull,pair.ps).count==0 &&
            flatProjectionDrawRecipes(pair.vs,0).count==0,
            "EDHM-variant projection requires both captured shader identities");
        expect(!flatProjectionDrawUnchanged(pair.vs,pair.ps),
            "EDHM-variant projected geometry cannot bypass jitter");
        for (size_t j=0;j<i;++j)
            expect(pair.vs!=epicEdhm[j].vs || pair.ps!=epicEdhm[j].ps,
                "EDHM census has no duplicate exact pairs");
    }
    expect(flatProjectionDrawUnchanged(0x525D47E3D5E2EFF4ull,0x4627DE2364DDE981ull) &&
        flatProjectionDrawRecipes(0x525D47E3D5E2EFF4ull,0x4627DE2364DDE981ull).count==0 &&
        !flatProjectionDrawUnchanged(0x525D47E3D5E2EFF4ull,0x0D617929FED842F1ull),
        "EDHM screen variant is unchanged only for its exact pair");
    // Epic 20260926_054653, all graphics settings maxed: stock heavy lighting
    // variants (no mod-patched bytes), classified from captured bytecode in
    // build/flat-audit-menu.
    const ObservedPair epicMaxed[] = {
        {0x546345D9FD8EFEC5ull,0xAFED1D4B087E18A9ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x4F5EDD992B016C8Dull,0xA51D9F0C69EEEBCFull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x24DE25E496342EB8ull,0x3D8442D2FC1DCADDull,2,FlatProjectionPatchLayout::ForwardDp4,10},
        {0x0357BBB2DEE43C1Full,0x70E6FCA6CF692D2Aull,2,FlatProjectionPatchLayout::ForwardDp4,10},
    };
    for (size_t i=0;i<sizeof(epicMaxed)/sizeof(epicMaxed[0]);++i) {
        const auto& pair=epicMaxed[i];
        const auto recipe=flatProjectionDrawRecipes(pair.vs,pair.ps);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==pair.slot && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==pair.layout &&
            recipe.requests[0].patches[0].byteOffset==pair.row*16,
            "maxed-settings exact pair patches only the measured vertex matrix span");
        expect(flatProjectionDrawRecipes(pair.vs,pair.ps^1ull).count==0 &&
            flatProjectionDrawRecipes(pair.vs^1ull,pair.ps).count==0 &&
            flatProjectionDrawRecipes(pair.vs,0).count==0,
            "maxed-settings projection requires both captured shader identities");
        expect(!flatProjectionDrawUnchanged(pair.vs,pair.ps),
            "maxed-settings projected lighting cannot bypass jitter");
        for (size_t j=0;j<i;++j)
            expect(pair.vs!=epicMaxed[j].vs || pair.ps!=epicMaxed[j].ps,
                "maxed-settings census has no duplicate exact pairs");
    }
    // Epic 20260926_134640 in-flight under the EDHM chain: mod-patched and
    // settings-tier variants of mapped VS families, plus the mod-patched
    // 7F89 glare VS, classified from captured bytecode in build/flat-audit-menu.
    const ObservedPair epicFlight[] = {
        {0xDB14AF2F2F33D220ull,0x98B178C1002F5CBCull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0xF5096E66B0E96BB4ull,0xBDA252C98F57C13Cull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x2046C2F60892FFB1ull,0x4757660E153ACDE9ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x4F35E78BB85BEEF8ull,0x36534E1FE44A2373ull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x8F0406C30FE7F2DCull,0xA8570CC2875ECC7Cull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x8F0406C30FE7F2DCull,0xA8A8C196617726EAull,1,FlatProjectionPatchLayout::ForwardColumns,269},
        {0x7F894EB5B6BA82A1ull,0x095030F27D2C362Aull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x9A80F437CC6C9D3Cull,0x16F88966C091FC55ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0xB7790CBFC6554097ull,0xB1CA8D8EEF7C886Dull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x1A6EE8FA9FE4F7B6ull,0x62FB9466E5F672F3ull,0,FlatProjectionPatchLayout::ForwardDp4,4},
        {0x5453D19B6D362364ull,0x289C3EA6EA3EFAF9ull,2,FlatProjectionPatchLayout::ForwardColumns,6},
        {0xB932058F26B76691ull,0x0FAE3495E01DE787ull,2,FlatProjectionPatchLayout::ForwardColumns,6},
        {0xDF3503CD07F9B10Cull,0x76BF170A625F18E3ull,2,FlatProjectionPatchLayout::ForwardColumns,6},
        {0x9611A454527F7FEBull,0x5270C41523EAF95Aull,2,FlatProjectionPatchLayout::ForwardColumns,7},
        {0xA2C2D5510BF1926Dull,0x4F39912FEED610E2ull,2,FlatProjectionPatchLayout::ForwardColumns,7},
        {0x9B34C331902DC1EDull,0x9FDA9FAB05B654BDull,2,FlatProjectionPatchLayout::ForwardColumns,8},
    };
    expect(sizeof(epicFlight)/sizeof(epicFlight[0])==16,
        "flight census complete");
    for (size_t i=0;i<sizeof(epicFlight)/sizeof(epicFlight[0]);++i) {
        const auto& pair=epicFlight[i];
        const auto recipe=flatProjectionDrawRecipes(pair.vs,pair.ps);
        expect(recipe.count==1 && recipe.requests[0].stage==FlatProjectionStage::Vertex &&
            recipe.requests[0].slot==pair.slot && recipe.requests[0].patchCount==1 &&
            recipe.requests[0].patches[0].layout==pair.layout &&
            recipe.requests[0].patches[0].byteOffset==pair.row*16,
            "flight exact pair patches only the measured vertex matrix span");
        expect(flatProjectionDrawRecipes(pair.vs,pair.ps^1ull).count==0 &&
            flatProjectionDrawRecipes(pair.vs^1ull,pair.ps).count==0 &&
            flatProjectionDrawRecipes(pair.vs,0).count==0,
            "flight projection requires both captured shader identities");
        expect(!flatProjectionDrawUnchanged(pair.vs,pair.ps),
            "flight projected geometry cannot bypass jitter");
        for (size_t j=0;j<i;++j)
            expect(pair.vs!=epicFlight[j].vs || pair.ps!=epicFlight[j].ps,
                "flight census has no duplicate exact pairs");
    }
    // Elite's Disable GUI effects (Frontier 2026-10-01, docs/ui-layer-2026-09-23.md): the cockpit holo panels are drawn with vs
    // 1989E6D3B405FDE0 / ps EAB8A1C95A13FFBE instead of the stock vs 9A80F437CC6C9D3C / ps A2965EC2931A39C8. The disassembly of the
    // new vertex shader writes SV_POSITION with the stock shader's idiom (dp4 against cb0[4..7], instructions 98..101 against the stock
    // 118..121), so it takes the stock recipe: slot 0, ForwardDp4, row 4 -- the same layout the stock pair's recipe selects.
    {
        const uint64_t offVs=0x1989E6D3B405FDE0ull, offPs=0xEAB8A1C95A13FFBEull, stockVs=0x9A80F437CC6C9D3Cull, stockPs=0xA2965EC2931A39C8ull;
        const auto off=flatProjectionDrawRecipes(offVs,offPs), stock=flatProjectionDrawRecipes(stockVs,stockPs);
        expect(off.count==1 && off.requests[0].stage==FlatProjectionStage::Vertex && off.requests[0].slot==0 &&
            off.requests[0].patchCount==1 && off.requests[0].patches[0].layout==FlatProjectionPatchLayout::ForwardDp4 &&
            off.requests[0].patches[0].byteOffset==4*16,
            "Disable GUI effects panel pair patches CB0[4..7] as a forward dp4 clip span");
        expect(stock.count==1 && off.requests[0].stage==stock.requests[0].stage && off.requests[0].slot==stock.requests[0].slot &&
            off.requests[0].patchCount==stock.requests[0].patchCount &&
            off.requests[0].patches[0].layout==stock.requests[0].patches[0].layout &&
            off.requests[0].patches[0].byteOffset==stock.requests[0].patches[0].byteOffset,
            "Disable GUI effects panel pair takes exactly the stock panel pair's recipe");
        expect(flatProjectionDrawRecipes(offVs,offPs^1ull).count==0 && flatProjectionDrawRecipes(offVs^1ull,offPs).count==0 &&
            flatProjectionDrawRecipes(offVs,0).count==0 && flatProjectionDrawRecipes(offVs,stockPs).count==0 &&
            flatProjectionDrawRecipes(stockVs,offPs).count==0 && flatProjectionDrawRecipes(0,offPs).count==0,
            "Disable GUI effects panel recipe requires both exact shader identities, and the two pairs do not cross");
        expect(!flatProjectionDrawUnchanged(offVs,offPs) && !flatProjectionDrawUnchanged(stockVs,stockPs),
            "the panel pairs are projected geometry and cannot be classed inert");
        // The setting off draws the stock pair and, under the EDHM chain, its mod-patched pixel shader: both answer as they did before.
        const auto edhm=flatProjectionDrawRecipes(stockVs,0x16F88966C091FC55ull);
        expect(edhm.count==1 && edhm.requests[0].slot==0 && edhm.requests[0].patches[0].layout==FlatProjectionPatchLayout::ForwardDp4 &&
            edhm.requests[0].patches[0].byteOffset==4*16 && flatProjectionDrawRecipes(stockVs,0).count==0,
            "setting off: the stock panel pair's mod-patched variant still takes the stock recipe, and the stock vertex shader alone names nothing");
        // The algebra the layout stands on, for this pair's own idiom: with rows 4..7 patched, a point's clip xy moves by the jitter times W and
        // its z and w do not move, so the panel jitters with the scene exactly as the stock panels do.
        FlatProjectionJitter pj{};
        expect(flatProjectionJitter(.375f,-.25f,1280,720,pj),"panel recipe pixel offset constructed");
        float rows[4][4]={{1.5f,0,0,.5f},{0,2,0,-1},{0,0,1,3},{0,0,.25f,2}};
        const float point[4]={.4f,-.2f,5,1};
        float before[4]{}, after[4]{};
        for (int row=0;row<4;++row) for (int col=0;col<4;++col) before[row]+=rows[row][col]*point[col];
        expect(flatJitterForwardDp4(rows,pj),"panel clip matrix patched");
        for (int row=0;row<4;++row) for (int col=0;col<4;++col) after[row]+=rows[row][col]*point[col];
        expect(std::abs(after[0]/after[3]-before[0]/before[3]-pj.ndcX)<.000001f && std::abs(after[1]/after[3]-before[1]/before[3]-pj.ndcY)<.000001f &&
            after[2]==before[2] && after[3]==before[3],
            "panel jitter moves clip xy by the offset in NDC and leaves depth and W");
    }
    const auto screenRay=flatProjectionDrawRecipes(0x41237E1DB6480A4Aull,0x447F4426B84FDA59ull);
    expect(screenRay.count==1 && screenRay.requests[0].stage==FlatProjectionStage::Vertex &&
        screenRay.requests[0].slot==1 && screenRay.requests[0].patchCount==1 &&
        screenRay.requests[0].patches[0].layout==FlatProjectionPatchLayout::InverseScreenRay &&
        screenRay.requests[0].patches[0].byteOffset==144*16 &&
        flatProjectionDrawRecipes(0x41237E1DB6480A4Aull,0x87EF79B19297B8C5ull).count==0,
        "Epic screen depth ray uses exact VS CB1[144..147]");
    float screenRows[4][4]={{2,3,4,5},{6,7,8,9},{10,11,12,13},{14,15,16,17}};
    float oldRay[3], shiftedRay[3];
    const float ndcX=.25f, ndcY=-.5f;
    for (int i=0;i<3;++i) oldRay[i]=ndcX*screenRows[0][i]+ndcY*screenRows[1][i]+screenRows[2][i]+screenRows[3][i];
    expect(flatJitterInverseScreenRay(screenRows,jitter),"Epic screen ray origin patched");
    bool rayInvariant=true;
    for (int i=0;i<3;++i) {
        shiftedRay[i]=(ndcX+jitter.ndcX)*screenRows[0][i]+(ndcY+jitter.ndcY)*screenRows[1][i]+screenRows[2][i]+screenRows[3][i];
        rayInvariant &= std::abs(shiftedRay[i]-oldRay[i])<.00001f;
    }
    expect(rayInvariant && screenRows[2][0]==10 && screenRows[2][1]==11 &&
        screenRows[2][2]==12 && screenRows[3][3]==17 &&
        screenRows[0][3]==5 && screenRows[1][3]==9,
        "Epic depth reconstruction ray follows screen jitter; depth and W preserved");
    expect(flatProjectionDispatchRecipes(0x823CC578F5510B24ull,1920,1080).count==0,"offline-only lighting variant is not live-associated");
    const auto lighting=flatProjectionDispatchRecipes(0x5998146D464F5C0Eull,1920,1080);
    expect(lighting.count==1 && lighting.requests[0].stage==FlatProjectionStage::Compute &&
        lighting.requests[0].patches[0].lighting.gridX==16 && lighting.requests[0].patches[0].lighting.gridY==9,"measured lighting recipe requests matching grid");
    return failures;
}
