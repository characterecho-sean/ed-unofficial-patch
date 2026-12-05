#pragma once
#include "frame_end_overlap_cases.h"
#include <atomic>
#include <cstddef>

namespace edvr::openxr::test::reflex_fixture {
inline bool processing=false,wrongActiveOwner=false,refuseSource=false,malformedSource=false;
inline uint64_t generation=0,nextToken=100;
inline unsigned closes=0,sourceCalls=0;
inline uint32_t answerSize=sizeof(EdupNativeReflexFrameTable);
inline uint64_t WINAPI pose(void*,uint64_t sequence) {return processing?sequence:0;}
inline uint32_t WINAPI active(void*) {return processing?1u:0u;}
inline HRESULT WINAPI close(void*) {++closes;return S_OK;}
inline void WINAPI submitted(void*,uint32_t,uint64_t,uint32_t) {}
inline HRESULT WINAPI source(void*,ID3D11Texture2D* texture,uint32_t,uint64_t sequence,EdupNativeReflexSource* out) {
  ++sourceCalls;*out={};if(!processing||refuseSource)return E_PENDING;
  if(malformedSource) {*out={sizeof(*out),EDUP_NATIVE_REFLEX_FRAME_VERSION_1,generation+1,77,sequence};return S_OK;}
  *out={sizeof(*out),EDUP_NATIVE_REFLEX_FRAME_VERSION_1,generation,++nextToken,sequence};
  return native_reflex::writeSource(texture,*out)?S_OK:E_FAIL;
}
// A private-data interface makes even a read observable: D3D11 AddRefs an
// interface returned by GetPrivateData, while erasing it Releases its hold.
// The host capture still uses a real WARP texture and the real treatment route.
struct PrivateDataProbe final:IUnknown {
  ID3D11Texture2D* texture=nullptr;
  std::atomic<ULONG> refs{1},adds{0},releases{0};
  explicit PrivateDataProbe(ID3D11Texture2D* value):texture(value) {}
  ~PrivateDataProbe() {
    texture->SetPrivateData(native_reflex::kSourceGuid,0,nullptr);
    texture->SetPrivateData(native_reflex::kFinalSourceGuid,0,nullptr);
    while(refs.load()>1)Release();
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,void** out) override {
    if(!out)return E_POINTER;*out=nullptr;
    if(iid!=__uuidof(IUnknown))return E_NOINTERFACE;
    *out=this;AddRef();return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override {++adds;return ++refs;}
  ULONG STDMETHODCALLTYPE Release() override {++releases;return --refs;}
  bool attach() {return texture->SetPrivateDataInterface(native_reflex::kSourceGuid,this)==S_OK&&
    texture->SetPrivateDataInterface(native_reflex::kFinalSourceGuid,this)==S_OK;}
};
struct QueryProbe final:IUnknown {
  unsigned queries=0;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID,void** out) override {++queries;if(out)*out=nullptr;return E_NOINTERFACE;}
  ULONG STDMETHODCALLTYPE AddRef() override {return 1;}
  ULONG STDMETHODCALLTYPE Release() override {return 1;}
};
}

#pragma comment(linker,"/export:edupAcquireNativeReflexFrame")
extern "C" HRESULT WINAPI edupAcquireNativeReflexFrame(const EdupNativeReflexFrameRequest* request,EdupNativeReflexFrameTable* table) {
  using namespace edvr::openxr::test::reflex_fixture;
  generation=request->generation;
  *table={answerSize,EDUP_NATIVE_REFLEX_FRAME_VERSION_1,&generation,pose,source,submitted,close,active};
  if(wrongActiveOwner)table->active=reinterpret_cast<decltype(table->active)>(
    GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"GetCurrentThreadId"));
  return S_OK;
}

namespace edvr::openxr::test {
template<class Check>void runReflexFrameCases(Check check) {
  using namespace reflex_fixture;
  using Microsoft::WRL::ComPtr;
  processing=false;wrongActiveOwner=refuseSource=malformedSource=false;nextToken=100;
  answerSize=sizeof(EdupNativeReflexFrameTable);closes=sourceCalls=0;
  OwnerBuiltFixture fixture;fixture.fake.shouldRender=true;
  check(fixture.route.bind()&&fixture.owner.start(),"Reflex test owner/render rendezvous");
  check(fixture.owner.invoke([&]{fixture.build();}),"Reflex host constructed on its actual owner");
  check(fixture.initialized&&fixture.hostPtr,"Reflex actual-submit fixture initialized");
  if(!fixture.initialized||!fixture.hostPtr){fixture.owner.stop();return;}
  auto& host=*fixture.hostPtr;
  // Publication and runtime-operation lifetimes have separate counters.
  // Every successful case below must work when their values differ.
  check(fixture.owner.invoke([&]{host.poses.retire(host.compositorGeneration);host.compositorGeneration=host.poses.begin();})&&
    host.compositorGeneration!=host.runtimeGeneration,"Reflex fixture separates compositor and provider generation domains");
  QueryProbe query;const vr::Texture_t queryTexture{&query,vr::API_DirectX,vr::ColorSpace_Gamma};
  host.reflexEyeSource(vr::Eye_Left,&queryTexture,17);
  check(query.queries==0,"cold Off does not QueryInterface a submitted texture for Reflex");

  ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
  const auto create=systemD3D11CreateDevice();
  check(create&&SUCCEEDED(create(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)),
    "Reflex host receipt WARP device");
  if(!device){fixture.owner.stop();return;}
  D3D11_TEXTURE2D_DESC desc{};desc.Width=desc.Height=4;desc.ArraySize=desc.MipLevels=1;
  desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> image;
  check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&image)),"Reflex host receipt texture");
  if(!image){fixture.owner.stop();return;}
  const EdupNativeReflexSource alias{sizeof(alias),EDUP_NATIVE_REFLEX_FRAME_VERSION_1,host.runtimeGeneration,76,16};
  auto changedAlias=alias;++changedAlias.frameToken;
  EdupNativeReflexSource inspected{};
  check(native_reflex::writeSource(image.Get(),alias)&&native_reflex::writeFinalSource(image.Get(),alias,true)&&
    native_reflex::readFinalSource(image.Get(),inspected)&&native_reflex::sameSource(inspected,alias),
    "finished pass-through source requires a matching provider raw receipt");
  check(native_reflex::writeSource(image.Get(),changedAlias)&&!native_reflex::readFinalSource(image.Get(),inspected),
    "provider reuse between final stamping and mirror reading invalidates a raw alias");
  check(native_reflex::writeFinalSource(image.Get(),alias,false)&&native_reflex::readFinalSource(image.Get(),inspected)&&
    native_reflex::sameSource(inspected,alias),"distinct treated outputs do not borrow raw input ownership");
  native_reflex::clearSource(image.Get());native_reflex::clearFinalSource(image.Get());
  host.frameViews[0]=host.frameGeometry.views[0];host.frameViews[1]=host.frameGeometry.views[1];
  host.frameContentViews[0]=host.frameViews[0];host.frameContentViews[1]=host.frameViews[1];
  check(fixture.initialized&&SUCCEEDED(host.captured.initialize(device.Get())),"Reflex host capture initialized");
  treatment_fixture::state={};treatment_fixture::state.thread=GetCurrentThreadId();treatment_fixture::state.passthrough=true;
  const auto provider=GetModuleHandleW(nullptr);
  check(host.temporal.acquire(provider,device.Get(),1)==S_OK&&host.sharpen.acquire(provider,device.Get(),1)==S_OK&&
    host.menu.acquire(provider,device.Get(),1)==S_OK,"Reflex test uses real host treatment clients");
  const vr::Texture_t texture{image.Get(),vr::API_DirectX,vr::ColorSpace_Gamma};
  const auto capture=[&](uint64_t sequence) {
    bool opened=false;
    check(fixture.owner.invoke([&]{
      host.clearReflexFinalEyes(0,true);
      opened=host.boundary.waitAndBegin()==XR_SUCCESS;host.boundary.setGeometryReady(true);
      host.activeFrameSequence=sequence;host.frameSpace=host.seated.space();
    })&&opened,"Reflex test opens an actual owner frame");
    const auto result=host.submitEye(host.compositorGeneration,vr::Eye_Left,&texture,nullptr,vr::Submit_Default);
    check(result==vr::VRCompositorError_None,"Reflex metadata policy preserves successful eye capture");
  };
  {
    PrivateDataProbe probe(image.Get());check(probe.attach(),"private-data read/erase probe attached");
    const auto adds=probe.adds.load(),releases=probe.releases.load();
    capture(17);capture(18);
    check(probe.adds.load()==adds&&probe.releases.load()==releases,
      "cold-Off production capture performs no Reflex private-data read, write or erase");
  }
  check(host.reflexFrames.acquire(provider,device.Get(),host.runtimeGeneration)==S_OK,"optional Reflex provider acquired");
  query.queries=0;host.reflexEyeSource(vr::Eye_Left,&queryTexture,17);
  check(query.queries==0&&sourceCalls==0,"paused provider refuses Reflex QI and source callbacks");
  {
    PrivateDataProbe probe(image.Get());check(probe.attach(),"paused provider metadata probe attached");
    const auto adds=probe.adds.load(),releases=probe.releases.load();capture(17);
    check(probe.adds.load()==adds&&probe.releases.load()==releases,
      "paused provider capture also skips private-data operations");
  }
  processing=true;
  auto poseInput=host.poses.read();poseInput.sequence=17;poseInput.posesAvailable=true;
  check(host.poses.publish(poseInput),"Reflex fixture publishes current XR frame");
  host.reflexEyeSource(vr::Eye_Left,&texture,17);capture(17);
  check(native_reflex::validSource(host.reflexFinalEyes[0].source)&&host.reflexFinalEyes[0].source.poseSequence==17,
    "owner capture carries matching active-frame source into final eye metadata");
  check(native_reflex::readFinalSource(image.Get(),inspected)&&inspected.poseSequence==17,
    "actual owner capture publishes only the separate finished-output stamp");
  check(fixture.owner.invoke([&]{host.clearReflexFinalEyes(0,true);})&&
    !native_reflex::readFinalSource(image.Get(),inspected)&&native_reflex::readSource(image.Get(),inspected)&&inspected.poseSequence==17,
    "normal owner frame advance invalidates final metadata while preserving the provider raw receipt");
  poseInput.sequence=18;check(host.poses.publish(poseInput),"next XR frame retires prior frame");
  host.reflexEyeSource(vr::Eye_Left,&texture,17);capture(18);
  check(!native_reflex::validSource(host.reflexFinalEyes[0].source),"owner capture rejects receipt from retired XR frame");
  check(host.reflexPoseFrameMismatches==1,"owner capture counts the explicit pose-frame mismatch");

  host.reflexEyeSource(vr::Eye_Left,&texture,18);capture(18);
  check(native_reflex::validSource(host.reflexFinalEyes[0].source),"current frame can qualify after a refusal");
  host.reflexEyeSource(vr::Eye_Left,&texture,18);
  refuseSource=true;host.reflexEyeSource(vr::Eye_Left,&texture,18);refuseSource=false;
  capture(18);
  check(!native_reflex::validSource(host.reflexFinalEyes[0].source),
    "refused caller cannot borrow a valid same-frame tag through the actual owner capture");
  host.reflexEyeSource(vr::Eye_Left,&texture,18);
  const EdupNativeReflexSource reused{sizeof(reused),EDUP_NATIVE_REFLEX_FRAME_VERSION_1,host.runtimeGeneration,9999,18};
  check(native_reflex::writeSource(image.Get(),reused),"a newer worker reuses the image before owner capture");
  capture(18);
  check(!native_reflex::validSource(host.reflexFinalEyes[0].source),
    "owner capture cannot replace the acknowledged frame token with a newer mutable tag");
  check(native_reflex::readSource(image.Get(),inspected)&&native_reflex::sameSource(inspected,reused),
    "active capture rejection preserves the provider's replacement raw stamp");
  ComPtr<ID3D11Texture2D> distinct;
  check(SUCCEEDED(device->CreateTexture2D(&desc,nullptr,&distinct)),"distinct final output for source-reuse rendezvous");
  if(distinct) {
    auto& pipeline=treatment_fixture::state;
    for(auto& output:pipeline.outputs)output=image;
    pipeline.outputs[3]=distinct;pipeline.passthrough=false;
    bool replaced=false;
    const EdupNativeReflexSource duringTreatment{sizeof(duringTreatment),EDUP_NATIVE_REFLEX_FRAME_VERSION_1,host.runtimeGeneration,9998,18};
    pipeline.beforeOutput=[&](char part,ID3D11Texture2D*) {
      if(part=='M'&&!replaced)replaced=native_reflex::writeSource(image.Get(),duringTreatment);
    };
    host.reflexEyeSource(vr::Eye_Left,&texture,18);capture(18);
    check(replaced&&!native_reflex::validSource(host.reflexFinalEyes[0].source)&&
      !native_reflex::readFinalSource(distinct.Get(),inspected),
      "distinct treatment output refuses a raw source replaced during the actual render rendezvous");
    check(native_reflex::readSource(image.Get(),inspected)&&native_reflex::sameSource(inspected,duringTreatment),
      "distinct-output refusal leaves the newer provider raw receipt intact");
    pipeline.beforeOutput={};pipeline.passthrough=true;for(auto& output:pipeline.outputs)output.Reset();
  }
  host.reflexEyeSource(vr::Eye_Left,&texture,18);
  host.reflexEyeSource(static_cast<vr::EVREye>(2),&texture,18);capture(18);
  check(!native_reflex::validSource(host.reflexFinalEyes[0].source),
    "an invalid source callback discards pending caller evidence before returning");
  host.reflexEyeSource(vr::Eye_Left,&texture,18);capture(18);
  check(native_reflex::validSource(host.reflexFinalEyes[0].source),"fresh acknowledged caller reaches final output");
  capture(18);
  check(!native_reflex::validSource(host.reflexFinalEyes[0].source),
    "a caller receipt is consumed once instead of authorizing a later unstamped Submit");
  host.reflexEyeSource(vr::Eye_Left,&texture,18);
  check(host.submitEye(host.compositorGeneration+1,vr::Eye_Left,&texture,nullptr,vr::Submit_Default)==vr::VRCompositorError_InvalidTexture,
    "a stale compositor generation refuses the Submit");
  capture(18);
  check(!native_reflex::validSource(host.reflexFinalEyes[0].source),
    "a refused Submit consumes caller evidence before its early return");
  host.reflexEyeSource(vr::Eye_Left,&texture,18);capture(18);
  host.reflexEyeSubmitted(vr::Eye_Right,0,false);
  check(fixture.owner.invoke([&]{host.clearReflexFinalEyes(0,true);})&&
    !native_reflex::readFinalSource(image.Get(),inspected)&&native_reflex::readSource(image.Get(),inspected)&&inspected.poseSequence==18,
    "unqualified rejected caller cannot discard final outputs needed for normal owner invalidation");
  host.reflexEyeSource(vr::Eye_Left,&texture,18);capture(18);
  processing=false;host.reflexEyeSource(vr::Eye_Left,&texture,18);processing=true;
  check(fixture.owner.invoke([&]{host.clearReflexFinalEyes(0,true);})&&
    !native_reflex::readFinalSource(image.Get(),inspected)&&native_reflex::readSource(image.Get(),inspected)&&inspected.poseSequence==18,
    "inactive caller cannot discard the output references needed after processing resumes");
  host.reflexEyeSource(vr::Eye_Left,&texture,18);capture(18);
  {
    PrivateDataProbe probe(image.Get());check(probe.attach(),"retirement probe replaces both metadata slots");
    const auto adds=probe.adds.load(),releases=probe.releases.load();
    processing=false;host.reflexEyeSource(vr::Eye_Left,&texture,18);
    check(probe.adds.load()==adds&&probe.releases.load()==releases,
      "Off caller preserves XR-owner cleanup ownership without any raw or final GUID operation");
  }
  processing=true;host.reflexEyeSource(vr::Eye_Left,&texture,18);capture(18);
  const EdupNativeReflexSource replacement{sizeof(replacement),EDUP_NATIVE_REFLEX_FRAME_VERSION_1,host.runtimeGeneration+1,999,91};
  check(native_reflex::writeSource(image.Get(),replacement),"replacement owner stamps reused output");
  processing=false;host.reflexEyeSource(vr::Eye_Left,&texture,18);
  EdupNativeReflexSource retained{};
  check(native_reflex::readSource(image.Get(),retained)&&native_reflex::sameSource(retained,replacement),
    "retired owner cleanup cannot erase a replacement output stamp");
  check(!host.reflexFrames.eyeSource(image.Get(),0,18)&&native_reflex::readSource(image.Get(),retained)&&
    native_reflex::sameSource(retained,replacement),
    "inactive client handle cannot erase a replacement receipt");
  processing=true;refuseSource=true;
  check(!host.reflexFrames.eyeSource(image.Get(),0,18)&&native_reflex::readSource(image.Get(),retained)&&
    native_reflex::sameSource(retained,replacement),
    "client cannot erase another receipt when a resumed provider refuses an old worker");
  check(native_reflex::writeSource(image.Get(),replacement),"replacement receipt restored for malformed-response case");
  refuseSource=false;malformedSource=true;
  check(!host.reflexFrames.eyeSource(image.Get(),0,18)&&native_reflex::readSource(image.Get(),retained)&&
    native_reflex::sameSource(retained,replacement),
    "client rejects a malformed response without erasing another receipt");
  processing=false;malformedSource=false;
  {
    PrivateDataProbe probe(image.Get());check(probe.attach(),"post-retirement metadata probe attached");
    const auto adds=probe.adds.load(),releases=probe.releases.load();capture(19);capture(20);
    check(probe.adds.load()==adds&&probe.releases.load()==releases,
      "retired provider performs no perpetual metadata cleanup after its retained outputs are released");
  }
  check(host.reflexFrames.close()==S_OK,"Reflex provider closes");
  const auto before=closes;wrongActiveOwner=true;
  check(host.reflexFrames.acquire(provider,device.Get(),host.runtimeGeneration)==E_NOINTERFACE&&closes==before+1,
    "a foreign passive-active callback is rejected before table publication");
  host.reflexFrames.close();
  wrongActiveOwner=false;answerSize=uint32_t(offsetof(EdupNativeReflexFrameTable,active));
  check(host.reflexFrames.acquire(provider,device.Get(),host.runtimeGeneration)==E_NOINTERFACE,
    "an older frame-table prefix safely loses the optional Reflex capability");
  answerSize=sizeof(EdupNativeReflexFrameTable);
  check(fixture.owner.stop(),"Reflex test owner stops");fixture.dispatcher.close();
  host.temporal.close();host.sharpen.close();host.menu.close();host.captured.shutdown();treatment_fixture::state={};
}
}
