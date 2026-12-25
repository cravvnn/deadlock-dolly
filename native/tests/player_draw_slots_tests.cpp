// Exercise the actual private capture owner, not a parallel queue implementation.
// No configure(), hooks, game, scene memory or installed DLL is used.
#include "../src/dolly_player_capture.cpp"
namespace dolly::hdr_tap {
void set_om_observer(OmObserver) noexcept {}
}
#include <d3d11sdklayers.h>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <filesystem>
using namespace dolly::player_capture;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); std::exit(1); } } while(0)
int main() {
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,
        D3D11_CREATE_DEVICE_DEBUG,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context)));
    Microsoft::WRL::ComPtr<ID3D11InfoQueue> info;
    CHECK(SUCCEEDED(device.As(&info)));
    D3D11_BUFFER_DESC desc{}; desc.ByteWidth=32; desc.StructureByteStride=32;
    desc.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    Microsoft::WRL::ComPtr<ID3D11Buffer> records,ids;
    CHECK(SUCCEEDED(device->CreateBuffer(&desc,nullptr,&records)));
    unsigned id=0; D3D11_SUBRESOURCE_DATA init{&id,0,0};
    desc={};desc.ByteWidth=4;desc.BindFlags=D3D11_BIND_VERTEX_BUFFER;
    CHECK(SUCCEEDED(device->CreateBuffer(&desc,&init,&ids)));
    sequenceV3=sequenceV2=aggregateMode=true;
    captureOwnership.open();armed=true;
    auto submit=[&](unsigned serial,bool redirect=true,bool corrupt=false) {
        auto* slot=available_draw_slot(0,AggregateDrawLimit); CHECK(slot);
        Write draw(2),start(8); CHECK(draw.event && start.event);
        slot->used=true;slot->drawEvent=draw.event-events.data()+1;slot->startEvent=start.event-events.data()+1;
        eventSlots.retain(unsigned(slot->drawEvent-1));eventSlots.retain(unsigned(slot->startEvent-1));
        unsigned words[8]={serial,1,2,3,4,5,6,7};
        start.event->w[8]=0;
        for(unsigned n=0;n<8;++n)start.event->w[18+n]=words[n];
        if(corrupt)++words[7];
        context->UpdateSubresource(records.Get(),0,nullptr,words,0,0);
        slot->pending=slot->snapshot.begin(context.Get(),records.Get(),ids.Get(),0,0);
        CHECK(slot->pending);slot->redirected=redirect;
        ++colorFrames[0].draws;
        return slot;
    };
    auto poll=[&] {
        context->Flush(); // Test-owned WARP only; production stays nonblocking.
        auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
        while(ring_snapshots_pending(0) && std::chrono::steady_clock::now()<deadline) {
            gpu_poll(context.Get());std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(!ring_snapshots_pending(0));
    };
    for(unsigned n=0;n<AggregateDrawLimit;++n)submit(n,false);
    CHECK(!available_draw_slot(0,AggregateDrawLimit)); // pending proof stays owned
    poll();CHECK(recordValid==AggregateDrawLimit);
    CHECK(!available_draw_slot(0,AggregateDrawLimit)); // GPU done, redirect still owns events
    for(unsigned n=0;n<AggregateDrawLimit;++n)gpuSlots[n].redirected=true;
    sequenceV3=false;CHECK(!available_draw_slot(0,AggregateDrawLimit));sequenceV3=true;
    // Continue one image far beyond the old limit, retaining all validated draws.
    for(unsigned batch=1;batch<8;++batch) {
        for(unsigned n=0;n<AggregateDrawLimit;++n)submit(batch*AggregateDrawLimit+n);
        poll();
    }
    CHECK(colorFrames[0].draws==1024 && recordValid==1024 && recordInvalid==0);
    CHECK(GpuSnapshot::pooled_bytes()==AggregateDrawLimit*36);
    auto* invalid=submit(1024,true,true);poll();
    CHECK(invalid->mismatch && !invalid->verified);
    // No rejected proof may be recycled or erased by successful neighbours.
    for(unsigned n=0;n<AggregateDrawLimit;++n)if(&gpuSlots[n]!=invalid)gpuSlots[n].redirected=false;
    CHECK(!available_draw_slot(0,AggregateDrawLimit));CHECK(invalid->mismatch);
    // Failed image ownership must retire as soon as GPU reads finish, even
    // when no successful seal/write can ever follow. An admitted callback
    // still prevents close, and failure diagnostics remain intact.
    colorFrames[0].prepared = true;
    colorFrames[0].truncated = true;
    captureOwnership.retain_prepared();
    sequenceStall = true;
    captureOwnership.begin_drain();
    {
        CaptureCallbackPin callback(captureOwnership, 12);
        CHECK(callback);
        CHECK(!captureOwnership.try_close(false));
        invalid->pending = true;
        colorFrames[0].capture.pending = true;
        retire_failed_images();
        CHECK(captureOwnership.prepared_pending());
        colorFrames[0].capture.pending = false;
        retire_failed_images();
        CHECK(captureOwnership.prepared_pending()); // snapshot still owns ring
        invalid->pending = false;
        colorFrames[0].capture.pending = true;
        retire_failed_images();
        CHECK(captureOwnership.prepared_pending()); // image still owns readback
        colorFrames[0].capture.pending = false;
        captureActive = true;
        lastTimeline = GetTickCount64();
        aggregateMode = false; // no new scene/image; completion-only Present
        present_boundary(context.Get());
        aggregateMode = true;
        captureActive = false;
        CHECK(!captureOwnership.prepared_pending());
        CHECK(!colorFrames[0].prepared && colorFrames[0].truncated && invalid->mismatch);
        CHECK(!captureOwnership.try_close(false));
        gpu_poll(context.Get()); // no double-retirement / counter underflow
        CHECK(!captureOwnership.prepared_pending());
    }
    sequenceWriterReady = true;
    framesSealed = 2; framesWritten = 1;
    CHECK(sequence_readbacks_drained()); // rejected sealed image need not be written
    sequenceStall = false;
    CHECK(!sequence_readbacks_drained()); // healthy capture still requires all images
    sequenceStall = true;
    CHECK(captureOwnership.try_close(false));
    CHECK(captureOwnership.finish_close());
    release_frame_slots(0);
    for(auto& slot:gpuSlots)slot.snapshot.release();
    CHECK(GpuSnapshot::pooled_bytes()==0);
    CHECK(!capture_sequence_complete(true,true,116,0,116,302,0,false,true,false));
    for(UINT64 n=0;n<info->GetNumStoredMessages();++n) {
        SIZE_T bytes=0;info->GetMessage(n,nullptr,&bytes);std::vector<unsigned char> storage(bytes);
        auto* message=reinterpret_cast<D3D11_MESSAGE*>(storage.data());info->GetMessage(n,message,&bytes);
        CHECK(message->Severity>D3D11_MESSAGE_SEVERITY_WARNING);
    }
    // Real pacing-file transport: terminal publication must bypass the 250ms
    // throttle after a progress report, even when cleanup finishes immediately.
    const auto output = std::filesystem::temp_directory_path() /
        (L"DollyPacingTerminal-" + std::to_wstring(GetCurrentProcessId()));
    CHECK(std::filesystem::create_directory(output));
    directory = output.wstring() + L"\\";
    captureRequest = "0123456789abcdef0123456789abcdef";
    captured = false; sequenceStall = false;
    publish_pacing();
    auto readPacing = [&] {
        std::ifstream input(output / "dolly_owner_pacing.txt");
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    CHECK(readPacing().find("\"error\":0") != std::string::npos);
    sequenceStall = true; captured = true;
    publish_pacing();
    CHECK(readPacing().find("\"error\":1") != std::string::npos);
    CHECK(readPacing().find("\"stage\":\"complete\"") != std::string::npos);
    CHECK(std::filesystem::remove(output / "dolly_owner_pacing.txt"));
    CHECK(std::filesystem::remove(output));
    directory.clear();
    // Stage: the reserved sandbox owner joins the Players matte in both modes
    // before the allowed list and without touching the class cache.
    playersOnly = true;
    const unsigned cachedBefore = ownerClassCount;
    CHECK(owner_is_player(dolly::scene_sandbox::kSandboxPlayersOwner, 0));
    CHECK(ownerClassCount == cachedBefore);
    // Unowned handles (0 / kNoOwner) must never enter ownerClasses.
    CHECK(!owner_is_player(0, 0));
    CHECK(!owner_is_player(dolly::scene_sandbox::kNoOwner, 0));
    CHECK(ownerClassCount == cachedBefore);
    // Scene-graph parent traversal: a child attachment (wearable / carried prop)
    // whose CGameSceneNode::m_pParent chains to a CitadelPlayerPawn must classify
    // as a player once link layout is discovered, and must NOT be poisoned if
    // encountered before discovery.
    {
        struct FakeCitadelPlayerPawn {
            virtual ~FakeCitadelPlayerPawn() = default;
            std::uintptr_t pad[3]{};
            std::uintptr_t sceneNode = 0;
        };
        struct FakeWearableAttachment {
            virtual ~FakeWearableAttachment() = default;
            std::uintptr_t pad[3]{};
            std::uintptr_t sceneNode = 0;
        };
        struct FakeWorldProp {
            virtual ~FakeWorldProp() = default;
            std::uintptr_t pad[3]{};
            std::uintptr_t sceneNode = 0;
        };
        struct FakeSceneNode {
            std::uintptr_t pad0[6]{};
            std::uintptr_t owner = 0;  // +0x30 (48)
            std::uintptr_t parent = 0; // +0x38 (56)
            std::uintptr_t pad1[4]{};
            std::uintptr_t embeddedLink = 0; // +0x60 (96)
        };
        struct FakeSceneObject {
            std::uintptr_t pad[34]{};
            std::uintptr_t link = 0; // +0x110 (272)
            std::uintptr_t tail[32]{}; // keep size > 0x180 so discovery scan stays inside object
        };
        FakeCitadelPlayerPawn pawn{};
        FakeWearableAttachment wearable{};
        FakeWorldProp prop{};
        // Keep test nodes > 0x200 bytes apart so the bounded discovery delta scan
        // on childScene cannot accidentally step onto the adjacent pawnNode on the stack.
        struct PaddedNode {
            FakeSceneNode node{};
            std::uintptr_t gap[96]{};
        };
        PaddedNode nodes[4]{};
        FakeSceneNode& pawnNode = nodes[0].node;
        FakeSceneNode& childNode = nodes[1].node;
        FakeSceneNode& secondaryPawnNode = nodes[2].node;
        FakeSceneNode& propNode = nodes[3].node;
        pawnNode.owner = reinterpret_cast<std::uintptr_t>(&pawn);
        pawn.sceneNode = reinterpret_cast<std::uintptr_t>(&pawnNode);
        childNode.owner = reinterpret_cast<std::uintptr_t>(&wearable);
        childNode.parent = reinterpret_cast<std::uintptr_t>(&pawnNode);
        wearable.sceneNode = reinterpret_cast<std::uintptr_t>(&childNode);
        secondaryPawnNode.owner = reinterpret_cast<std::uintptr_t>(&pawn);
        secondaryPawnNode.parent = reinterpret_cast<std::uintptr_t>(&pawnNode);
        propNode.owner = reinterpret_cast<std::uintptr_t>(&prop);
        prop.sceneNode = reinterpret_cast<std::uintptr_t>(&propNode);
        FakeSceneObject pawnScene{}, childScene{}, secondaryScene{}, propScene{};
        pawnScene.link = reinterpret_cast<std::uintptr_t>(&pawnNode.embeddedLink);
        childScene.link = reinterpret_cast<std::uintptr_t>(&childNode.embeddedLink);
        secondaryScene.link = reinterpret_cast<std::uintptr_t>(&secondaryPawnNode.embeddedLink);
        propScene.link = reinterpret_cast<std::uintptr_t>(&propNode.embeddedLink);

        ownerFieldOffset = static_cast<std::uint32_t>(offsetof(FakeSceneNode, owner));
        parentFieldOffset = static_cast<std::uint32_t>(offsetof(FakeSceneNode, parent));
        sceneNodeFieldOffset = static_cast<std::uint32_t>(offsetof(FakeCitadelPlayerPawn, sceneNode));
        ownerClassCount = ownerClassRotate = discoveredLinkOffset = discoveredLinkDelta = 0;
        discoveredLinkOffsetAtomic.store(0);
        stageHiddenPawnEntity = 0;
        // Seeing the child attachment before discovery must not permanently cache false.
        CHECK(!owner_is_player(0x5002, reinterpret_cast<std::uintptr_t>(&childScene)));
        CHECK(ownerClassCount == 0);
        // Pawn triggers link discovery, then child + secondary node both classify true.
        CHECK(owner_is_player(0x5001, reinterpret_cast<std::uintptr_t>(&pawnScene)));
        CHECK(discoveredLinkOffset == offsetof(FakeSceneObject, link));
        CHECK(discoveredLinkDelta == offsetof(FakeSceneNode, embeddedLink));
        CHECK(owner_is_player(0x5002, reinterpret_cast<std::uintptr_t>(&childScene)));
        CHECK(owner_is_player(0x5003, reinterpret_cast<std::uintptr_t>(&secondaryScene)));
        CHECK(!owner_is_player(0x5004, reinterpret_cast<std::uintptr_t>(&propScene)));
        // Hiding the Stage pawn must also exclude its child attachments.
        ownerClassCount = ownerClassRotate = 0;
        set_stage_hidden_handle(0x5001);
        CHECK(!owner_is_player(0x5001, reinterpret_cast<std::uintptr_t>(&pawnScene)));
        CHECK(stageHiddenPawnEntity == reinterpret_cast<std::uintptr_t>(&pawn));
        CHECK(!owner_is_player(0x5002, reinterpret_cast<std::uintptr_t>(&childScene)));

        // Particle-attached C_OP_RenderModels (soul bag / carried urn):
        // verify dynamic prologue extraction, CP0 map lookup, child collection
        // walk, bidirectional CMDL <-> CSceneObject proof, and Stage hide exclusion.
        {
            // Minimal synthetic prologues matching live particles.dll and scenesystem.dll.
            alignas(16) unsigned char fakeParticlesMem[4096]{};
            // Put fake vtables & code inside fakeParticlesMem so addr_in_range succeeds.
            auto* collVt = reinterpret_cast<std::uintptr_t*>(fakeParticlesMem + 0x000);
            auto* setEntCode = fakeParticlesMem + 0x500;
            auto* simCode = fakeParticlesMem + 0x600;
            auto* hierCode = fakeParticlesMem + 0x700;
            auto* slot30Code = fakeParticlesMem + 0x800;
            auto* slot49Code = fakeParticlesMem + 0x900;
            auto* getSceneCode = fakeParticlesMem + 0xa00;
            const unsigned char kSetEnt[] = {
                0x3b, 0xb9, 0x6c, 0x01, 0x00, 0x00, // cmp edi, [rcx+0x16c]
                0x48, 0x8b, 0x81, 0x70, 0x01, 0x00, 0x00, // mov rax, [rcx+0x170]
                0x48, 0x69, 0xc9, 0xe0, 0x00, 0x00, 0x00, // imul rcx, rcx, 0xe0
                0x48, 0x03, 0x8b, 0x78, 0x01, 0x00, 0x00, // add rcx, [rbx+0x178]
                0x4c, 0x89, 0x41, 0x60,                   // mov [rcx+0x60], r8
            };
            const unsigned char kSim[] = {
                0x83, 0x7b, 0x74, 0x00,                   // cmp dword [rbx+0x74], 0
                0x44, 0x39, 0x8b, 0x68, 0x01, 0x00, 0x00, // cmp [rbx+0x168], r9d
                0x48, 0x8b, 0x83, 0x78, 0x01, 0x00, 0x00, // mov rax, [rbx+0x178]
                0x4d, 0x8d, 0x80, 0xe0, 0x00, 0x00, 0x00, // lea r8, [r8+0xe0]
            };
            const unsigned char kHier[] = {
                0x48, 0x8b, 0x5b, 0x20, // mov rbx, [rbx+0x20]
                0x90, 0x90,
                0x48, 0x8b, 0x5b, 0x30, // mov rbx, [rbx+0x30]
            };
            const unsigned char kSlot30[] = {
                0x8b, 0x89, 0x20, 0x01, 0x00, 0x00, // mov ecx, [rcx+0x120]
                0xb8, 0x01, 0x00, 0x00, 0x00,       // mov eax, 1
                0x48, 0xd3, 0xe0,                   // shl rax, cl
            };
            const unsigned char kSlot49[] = {
                0x48, 0x63, 0x81, 0x20, 0x01, 0x00, 0x00, // movsxd rax, [rcx+0x120]
                0x48, 0x8b, 0xbc, 0xc2, 0xe0, 0x02, 0x00, 0x00, // mov rdi, [rdx+rax*8+0x2e0]
                0x39, 0x5a, 0x74,                         // cmp [rdx+0x74], ebx
            };
            const unsigned char kGetScene[] = {
                0x48, 0x8b, 0x81, 0xa0, 0x00, 0x00, 0x00, 0xc3, // mov rax, [rcx+0xa0]; ret
            };
            std::memcpy(setEntCode, kSetEnt, sizeof(kSetEnt));
            std::memcpy(simCode, kSim, sizeof(kSim));
            std::memcpy(hierCode, kHier, sizeof(kHier));
            std::memcpy(slot30Code, kSlot30, sizeof(kSlot30));
            std::memcpy(slot49Code, kSlot49, sizeof(kSlot49));
            std::memcpy(getSceneCode, kGetScene, sizeof(kGetScene));
            collVt[0x90 / 8] = reinterpret_cast<std::uintptr_t>(setEntCode);
            collVt[0x108 / 8] = reinterpret_cast<std::uintptr_t>(simCode);
            collVt[0x408 / 8] = reinterpret_cast<std::uintptr_t>(hierCode);

            // Real C++ RTTI objects whose class names contain C_OP_RenderModels and CMDL.
            struct FakeC_OP_RenderModels {
                virtual ~FakeC_OP_RenderModels() = default;
                unsigned char pad[0x118]{};
                std::int32_t modelAttr = 3; // at +0x120
            };
            struct FakeCMDL {
                virtual ~FakeCMDL() = default;
                unsigned char pad[0x98]{};
                std::uintptr_t sceneObj = 0; // at +0xa0
                unsigned char pad2[0x88]{};
                std::int32_t animMode = 0;   // at +0x130
                unsigned char pad3[0x0d]{};
                std::uint16_t dirty = 0;     // at +0x141
            };
            FakeC_OP_RenderModels fakeRenderer{};
            FakeCMDL fakeCmdl{};
            FakeSceneObject bagScene{}, unrelatedScene{};
            fakeCmdl.sceneObj = reinterpret_cast<std::uintptr_t>(&bagScene);
            bagScene.link = reinterpret_cast<std::uintptr_t>(&fakeCmdl) + 8;

            // Pre-seed resolved renderModels/CMDL vtables using real RTTI check helpers
            // on fakeRenderer and fakeCmdl, while collVt exercises full prologue parsing.
            CHECK(class_name_contains(reinterpret_cast<std::uintptr_t>(&fakeRenderer), "C_OP_RenderModels"));
            CHECK(class_name_contains(reinterpret_cast<std::uintptr_t>(&fakeCmdl), "CMDL"));
            // Synthetic vtable slot buffers for renderer & CMDL inside fakeParticlesMem:
            auto* rmVt = reinterpret_cast<std::uintptr_t*>(fakeParticlesMem + 0xb00);
            rmVt[30] = reinterpret_cast<std::uintptr_t>(slot30Code);
            rmVt[49] = reinterpret_cast<std::uintptr_t>(slot49Code);
            auto* cmdlVt = reinterpret_cast<std::uintptr_t*>(fakeParticlesMem + 0xd00);
            cmdlVt[0xb0 / 8] = reinterpret_cast<std::uintptr_t>(getSceneCode);

            // Build root collection (CP0 -> pawn) + child collection (holding_gold_neutral_model).
            alignas(16) unsigned char rootColl[0x400]{};
            alignas(16) unsigned char childColl[0x400]{};
            alignas(16) unsigned char cpInfo[0xe0]{};
            std::uint8_t cpMap[4]{0, 0xff, 0xff, 0xff};
            std::uintptr_t rendererPtrs[1]{reinterpret_cast<std::uintptr_t>(&fakeRenderer)};
            alignas(16) unsigned char defObj[0xc0]{};
            std::int32_t one = 1;
            std::memcpy(defObj + 0xa0, &one, 4);
            std::uintptr_t rarrPtr = reinterpret_cast<std::uintptr_t>(rendererPtrs);
            std::memcpy(defObj + 0xa8, &rarrPtr, 8);
            std::uintptr_t defHandle = reinterpret_cast<std::uintptr_t>(defObj);
            std::uintptr_t defHandlePtr = reinterpret_cast<std::uintptr_t>(&defHandle);
            std::uintptr_t cmdlArray[1]{reinterpret_cast<std::uintptr_t>(&fakeCmdl)};
            std::uintptr_t cmdlArrayPtr = reinterpret_cast<std::uintptr_t>(cmdlArray);

            std::uintptr_t collVtPtr = reinterpret_cast<std::uintptr_t>(collVt);
            std::uintptr_t childPtr = reinterpret_cast<std::uintptr_t>(childColl);
            std::uintptr_t cpMapPtr = reinterpret_cast<std::uintptr_t>(cpMap);
            std::uintptr_t cpInfoPtr = reinterpret_cast<std::uintptr_t>(cpInfo);
            std::uintptr_t pawnPtr = reinterpret_cast<std::uintptr_t>(&pawn);
            std::memcpy(rootColl + 0x00, &collVtPtr, 8);
            std::memcpy(rootColl + 0x20, &childPtr, 8);
            std::memcpy(rootColl + 0x168, &one, 4);
            std::int32_t cpMax = 0;
            std::memcpy(rootColl + 0x16c, &cpMax, 4);
            std::memcpy(rootColl + 0x170, &cpMapPtr, 8);
            std::memcpy(rootColl + 0x178, &cpInfoPtr, 8);
            std::memcpy(cpInfo + 0x60, &pawnPtr, 8);

            std::memcpy(childColl + 0x00, &collVtPtr, 8);
            std::memcpy(childColl + 0x18, &defHandlePtr, 8);
            std::memcpy(childColl + 0x74, &one, 4);
            std::memcpy(childColl + 0x2e0 + 3 * 8, &cmdlArrayPtr, 8);

            // Point renderer/cmdl vtables to the synthetic vtables for the prologue-parsed path,
            // and install a test snapshot callback returning {effect, rootColl}.
            particleOffsets = {};
            particleOffsets.renderModelsResolved = true;
            particleOffsets.renderModelsVtable = value<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(&fakeRenderer));
            particleOffsets.modelAttrOff = static_cast<std::uint32_t>(offsetof(FakeC_OP_RenderModels, modelAttr));
            particleOffsets.attrTableOff = 0x2e0;
            particleOffsets.cmdlResolved = true;
            particleOffsets.cmdlCanPromote = true;
            particleOffsets.cmdlVtable = value<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(&fakeCmdl));
            particleOffsets.cmdlSceneObjOff = static_cast<std::uint32_t>(offsetof(FakeCMDL, sceneObj));
            particleOffsets.cmdlAnimModeOff = static_cast<std::uint32_t>(offsetof(FakeCMDL, animMode));
            particleOffsets.cmdlDirtyOff = static_cast<std::uint32_t>(offsetof(FakeCMDL, dirty));
            // Verify resolve_collection_offsets + resolve_cmdl_scene_object directly.
            CHECK(resolve_collection_offsets(collVtPtr,
                reinterpret_cast<std::uintptr_t>(fakeParticlesMem), sizeof(fakeParticlesMem)));
            CHECK(particleOffsets.cpMapOff == 0x170 && particleOffsets.cpEntityOff == 0x60);
            std::uintptr_t resolvedScene = 0;
            fakeCmdl.animMode = 0;
            fakeCmdl.dirty = 0;
            CHECK(resolve_cmdl_scene_object(reinterpret_cast<std::uintptr_t>(&fakeCmdl),
                                            resolvedScene));
            CHECK(resolvedScene == reinterpret_cast<std::uintptr_t>(&bagScene));
            // Rigid/static CMDL (mode 0, e.g. soul_container.vmdl) is promoted to mode 1 + dirty 0x0101.
            CHECK(fakeCmdl.animMode == 1 && fakeCmdl.dirty == 0x0101u);
            // Animated CMDL (mode 2) must be left untouched.
            fakeCmdl.animMode = 2;
            fakeCmdl.dirty = 0;
            bagScene.link = 0x123456789abcde00ULL;
            resolvedScene = 0;
            CHECK(resolve_cmdl_scene_object(reinterpret_cast<std::uintptr_t>(&fakeCmdl),
                                            resolvedScene));
            CHECK(resolvedScene == reinterpret_cast<std::uintptr_t>(&bagScene));
            CHECK(fakeCmdl.animMode == 2 && fakeCmdl.dirty == 0);
            // Non-CMDL object must still be rejected.
            CHECK(!resolve_cmdl_scene_object(reinterpret_cast<std::uintptr_t>(&fakeRenderer),
                                             resolvedScene));
            bagScene.link = reinterpret_cast<std::uintptr_t>(&fakeCmdl) + 8;

            // Temporarily wire a snapshot returning {&rootColl, &rootColl} and verify:
            // (a) excluded while stageHidden hides &pawn, (b) matched once unhidden!
            static std::uintptr_t sRoot = 0, sBase = 0, sSize = 0;
            sRoot = reinterpret_cast<std::uintptr_t>(rootColl);
            sBase = reinterpret_cast<std::uintptr_t>(fakeParticlesMem);
            sSize = sizeof(fakeParticlesMem);
            set_particle_effect_snapshot(
                [](ActiveParticleEffect* out, std::size_t max_out,
                   std::uintptr_t* pb, std::uintptr_t* ps) noexcept -> std::size_t {
                    if (!out || !max_out) return 0;
                    out[0] = {sRoot, sRoot};
                    if (pb) *pb = sBase;
                    if (ps) *ps = sSize;
                    return 1;
                });
            // Because renderer vtable isn't inside fakeParticlesMem when using real C++ vtable,
            // widen range to include fakeRenderer's vtable only via resolved cache check:
            sBase = (std::min)(sBase, particleOffsets.renderModelsVtable);
            const auto endAddr = (std::max)(reinterpret_cast<std::uintptr_t>(fakeParticlesMem) + sizeof(fakeParticlesMem),
                                            particleOffsets.renderModelsVtable + 0x400);
            sSize = endAddr - sBase;

            particleScenesFrame.store(0);
            // Still stage-hidden on &pawn -> bag must be excluded!
            CHECK(!particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&bagScene), 100));
            set_stage_hidden_handle(0);
            // Unhidden -> bag matches and unrelated scene object does not!
            CHECK(particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&bagScene), 101));
            CHECK(!particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&unrelatedScene), 101));

            // Real Source 2 path: CP0 stores a 32-bit CEntityHandle (zero-extended in 64-bit)
            // matching scene_obj.m_hOwner in ownerClasses.
            std::uintptr_t playerHandleVal = 0x5001u;
            std::memcpy(cpInfo + 0x60, &playerHandleVal, 8);
            // Before 0x5001 is registered in ownerClasses, CP0 handle does not match;
            // once owner_is_player registers 0x5001, even the SAME engine frame refreshes!
            CHECK(!particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&bagScene), 102));
            CHECK(owner_is_player(0x5001u, reinterpret_cast<std::uintptr_t>(&pawnScene)));
            CHECK(particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&bagScene), 102));
            // Stage-hidden handle must exclude its particle models too.
            set_stage_hidden_handle(0x5001u);
            CHECK(!particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&bagScene), 103));
            set_stage_hidden_handle(0);
            // Off-screen player 32-bit CEntityHandle (never seen by owner_is_player yet)
            // resolves immediately via set_entity_handle_resolver so warmup promotes its
            // CMDL before the hero first enters the camera frustum.
            static std::uintptr_t sOffscreenPawn = 0;
            sOffscreenPawn = reinterpret_cast<std::uintptr_t>(&pawn);
            set_entity_handle_resolver([](std::uint32_t handle) noexcept -> std::uintptr_t {
                return handle == 0x6002u ? sOffscreenPawn : 0;
            });
            std::uintptr_t offscreenHandleVal = 0x6002u;
            std::memcpy(cpInfo + 0x60, &offscreenHandleVal, 8);
            CHECK(particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&bagScene), 104));
            // Stage-hidden handle still excludes off-screen handle match.
            set_stage_hidden_handle(0x6002u);
            CHECK(!particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&bagScene), 105));
            set_stage_hidden_handle(0);
            // Unknown 32-bit handle (non-player / world) must not match.
            std::uintptr_t worldHandleVal = 0x9999u;
            std::memcpy(cpInfo + 0x60, &worldHandleVal, 8);
            CHECK(!particle_scene_is_player(reinterpret_cast<std::uintptr_t>(&bagScene), 106));

            set_entity_handle_resolver(nullptr);
            set_particle_effect_snapshot(nullptr);
            particleOffsets = {};
            particleScenesFrame.store(0);
            particleScenesCount.store(0);
            particleScenesPlayerGen.store(0);
        }

        set_stage_hidden_handle(0);
        ownerFieldOffset = parentFieldOffset = sceneNodeFieldOffset = 0;
        ownerClassCount = ownerClassRotate = discoveredLinkOffset = discoveredLinkDelta = 0;
        discoveredLinkOffsetAtomic.store(0);
        ownerClassPlayerVersion.store(0);
        stageHiddenPawnEntity = 0;
    }
    playersOnly = false;
    allowedCount = 0;
    CHECK(owner_is_player(dolly::scene_sandbox::kSandboxPlayersOwner, 0));
    CHECK(!owner_is_player(0x1234, 0));
    CHECK(!owner_is_player(dolly::scene_sandbox::kNoOwner, 0));
    // The persistent Stage slot survives per-frame attach hiding and clears.
    set_stage_hidden_handle(0x4321);
    CHECK(stage_hidden_handle() == 0x4321 && hidingActive.load());
    set_hidden_handle(0x55, 3);
    set_hidden_handle(0, 4);
    CHECK(stage_hidden_handle() == 0x4321 && hidingActive.load() && hidden_handle() == 0);
    set_stage_hidden_handle(0);
    CHECK(stage_hidden_handle() == 0 && !hidingActive.load());
    set_hidden_handle(0x55, 3);
    set_stage_hidden_handle(0x4321);
    set_stage_hidden_handle(0);
    CHECK(hidingActive.load() && hidden_handle() == 0x55);
    set_hidden_handle(0, 4);
    CHECK(!hidingActive.load());
    // Regression test for live build 6947 0xC0000409 crash: OMSetRenderTargets hook
    // re-entering crypto_observe_om while gCryptoMutex is held on the same thread
    // (for example during crypto_deposit_sample's CsStateGuard OM unbind/restore)
    // must never deadlock or throw std::system_error out of noexcept.
    {
        D3D11_TEXTURE2D_DESC hdr_desc{};
        hdr_desc.Width = 320;
        hdr_desc.Height = 180;
        hdr_desc.MipLevels = 1;
        hdr_desc.ArraySize = 1;
        hdr_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        hdr_desc.SampleDesc = {1, 0};
        hdr_desc.Usage = D3D11_USAGE_DEFAULT;
        hdr_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> hdr_tex;
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> hdr_rtv;
        CHECK(SUCCEEDED(device->CreateTexture2D(&hdr_desc, nullptr, &hdr_tex)));
        CHECK(SUCCEEDED(device->CreateRenderTargetView(hdr_tex.Get(), nullptr, &hdr_rtv)));

        D3D11_TEXTURE2D_DESC dsv_desc = hdr_desc;
        dsv_desc.Format = DXGI_FORMAT_D32_FLOAT;
        dsv_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> dsv_tex;
        Microsoft::WRL::ComPtr<ID3D11DepthStencilView> dsv_view;
        CHECK(SUCCEEDED(device->CreateTexture2D(&dsv_desc, nullptr, &dsv_tex)));
        constexpr char kSceneDsvName[] = "scratchrendertarget_1_320x180_14_1.vtex";
        CHECK(SUCCEEDED(dsv_tex->SetPrivateData(WKPDID_D3DDebugObjectName,
                                                sizeof(kSceneDsvName) - 1, kSceneDsvName)));
        CHECK(SUCCEEDED(device->CreateDepthStencilView(dsv_tex.Get(), nullptr, &dsv_view)));

        crypto_set_armed(true, dolly::aov::kMaskCryptoAny);
        ID3D11RenderTargetView* rtvs[1] = {hdr_rtv.Get()};
        crypto_observe_om(context.Get(), 1u, rtvs, dsv_view.Get());
        CHECK(gCryptoOnSceneTarget);

        // Source 2 hybrid deferred + forward regression: 3-4 MRT G-buffer
        // (R10G10B10A2_TYPELESS) sharing the verified scene DSV must activate
        // Cryptomatte, while 1-RTV non-HDR Z-prepass on the same DSV must not.
        D3D11_TEXTURE2D_DESC gb_desc = hdr_desc;
        gb_desc.Format = DXGI_FORMAT_R10G10B10A2_TYPELESS;
        D3D11_RENDER_TARGET_VIEW_DESC gb_rtv_desc{};
        gb_rtv_desc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
        gb_rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> gb_tex[4];
        Microsoft::WRL::ComPtr<ID3D11RenderTargetView> gb_rtv[4];
        ID3D11RenderTargetView* gb_ptrs[4]{};
        for (int g = 0; g < 4; ++g) {
            CHECK(SUCCEEDED(device->CreateTexture2D(&gb_desc, nullptr, &gb_tex[g])));
            CHECK(SUCCEEDED(device->CreateRenderTargetView(gb_tex[g].Get(), &gb_rtv_desc, &gb_rtv[g])));
            gb_ptrs[g] = gb_rtv[g].Get();
        }
        crypto_observe_om(context.Get(), 1u, gb_ptrs, dsv_view.Get());
        CHECK(!gCryptoOnSceneTarget);
        crypto_observe_om(context.Get(), 4u, gb_ptrs, dsv_view.Get());
        CHECK(gCryptoOnSceneTarget);
        crypto_observe_om(context.Get(), 1u, rtvs, dsv_view.Get());
        CHECK(gCryptoOnSceneTarget);
        // OMSetRenderTargetsAndUnorderedAccessViews with KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL
        // must preserve the active scene target state instead of disabling Cryptomatte mid-pass.
        crypto_observe_om(context.Get(), D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, nullptr,
                          nullptr);
        CHECK(gCryptoOnSceneTarget);
        {
            // Simulate OMSetRenderTargets hook re-entering while gCryptoMutex is held.
            std::lock_guard<std::mutex> lock(gCryptoMutex);
            crypto_observe_om(context.Get(), 0u, nullptr, nullptr);
            crypto_observe_om(context.Get(), 1u, rtvs, dsv_view.Get());
        }
        // Exercise full draw -> deposit (including empty sub-sample) -> resolve cycle.
        CHECK(gCryptoAccum.prepare(device.Get(), 320u, 180u));
        CHECK(crypto_deposit_sample(device.Get(), context.Get(), 1.0f, true));
        dolly::crypto::CapturedFrame cf{};
        CHECK(crypto_resolve_frame(device.Get(), context.Get(),
                                   dolly::aov::kMaskCryptoObject, 1.0f, cf));
        CHECK(cf.valid() && cf.layers.size() == 1u);
        crypto_set_armed(false, 0u);
    }
    armed=false;
    std::puts("PASS actual capture owner: 1024 draws/128 proof slots, exact GPU verification, redirect barrier, mismatch retained, pool released.");
}
