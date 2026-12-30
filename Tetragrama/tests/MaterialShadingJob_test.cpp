#include <Tetragrama/Panels/MaterialShadingJob.h>
#include <ZEngine/Core/Memory/MemoryManager.h>
#include <ZEngine/Core/VFS/Meta/MetaFileIO.h>
#include <ZEngine/Core/VFS/VFSContext.h>
#include <ZEngine/Core/VFS/VFSMemoryBackend.h>
#include <ZEngine/Helpers/MemoryOperations.h>
#include <ZEngine/Importers/AssetTypes.h>
#include <ZEngine/Importers/MaterialAssetDocument.h>
#include <ZEngine/Managers/AssetManager.h>
#include <gtest/gtest.h>
#include <cstring>

using namespace ZEngine;
using namespace Core::VFS;
using Tetragrama::Panels::MaterialShadingJob;

namespace
{
    constexpr size_t SmallArenaMegabytes        = 32;
    constexpr size_t AssetManagerArenaMegabytes = 512;
    constexpr size_t MaterialReadCapacity       = 1024;
} // namespace

TEST(MaterialShadingJobTest, SavesMaterialAndKeepsIdentityAndUnrelatedSourceData)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(SmallArenaMegabytes), {});
    VFSMemoryBackend backend = {};
    backend.Initialize(&memory.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const auto        path   = VFSPath::Parse("/material.zematerial").Value();
    constexpr cstring source = R"({"uuid":"00000000-0000-0000-0000-000000000001","name":"test","custom":{"keep":"yes"}})";
    ASSERT_TRUE(backend.WriteFile(path, {reinterpret_cast<const uint8_t*>(source), std::strlen(source)}).Succeeded());
    MetaFileData meta = {};
    meta.AssetUUID    = uuids::uuid::from_string("00000000-0000-0000-0000-000000000001").value();
    Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "GltfImporter");
    ASSERT_TRUE(MetaFileIO::Write(vfs, path, meta).Succeeded());

    MaterialShadingJob job = {};
    job.SetSubmitter([](void*, void* work, void (*run)(void*)) {
        run(work);
        return true;
    });
    ASSERT_TRUE(job.Request(vfs, path, Rendering::Materials::ShadingModel::Unlit));
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::Saved);
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::Idle);
    auto opened = vfs.Open(path, VFSOpenFlags::Read);
    ASSERT_TRUE(opened.Succeeded());
    Core::Containers::FixedArray<uint8_t, MaterialReadCapacity> bytes = {};
    const auto                                                  read  = opened.Value()->ReadAll({bytes.data(), bytes.size()});
    ASSERT_TRUE(read.Succeeded());
    vfs.Close(opened.Value());
    Importers::AssetCodec::MaterialAssetReader reader   = {};
    const auto                                 material = reader.Read({bytes.data(), read.Value()}, {}, ZMega(1), Importers::AssetCodec::MaterialReadPolicy::SourceCompatible);
    ASSERT_TRUE(material.Succeeded());
    EXPECT_EQ(material.Value()->Shading, Rendering::Materials::ShadingModel::Unlit);
    EXPECT_EQ(material.Value()->UUID, meta.AssetUUID);
    const auto updated = MetaFileIO::Read(vfs, path);
    ASSERT_TRUE(updated.Succeeded());
    EXPECT_EQ(updated.Value().AssetUUID, meta.AssetUUID);
    EXPECT_EQ(updated.Value().SourceHash, MetaFileIO::ComputeHash(vfs, path).Value());
    job.ShutdownAfterWorkersJoined();
    vfs.Shutdown();
}

TEST(MaterialShadingJobTest, ReloadsLoadedMaterialAndPublishesMatchingMetadata)
{
    ASSERT_EQ(Managers::AssetManager::Instance(), nullptr);
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(AssetManagerArenaMegabytes), {});
    Managers::AssetManager::Initialize(&memory.MainArena, nullptr, "/project");
    VFSMemoryBackend backend = {};
    backend.Initialize(&memory.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const auto        path   = VFSPath::Parse("/material.zematerial").Value();
    constexpr cstring source = R"({"uuid":"00000000-0000-0000-0000-000000000001","name":"test"})";
    ASSERT_TRUE(backend.WriteFile(path, {reinterpret_cast<const uint8_t*>(source), std::strlen(source)}).Succeeded());
    MetaFileData meta = {};
    meta.AssetUUID    = uuids::uuid::from_string("00000000-0000-0000-0000-000000000001").value();
    Helpers::secure_strcpy(meta.ImporterName, sizeof(meta.ImporterName), "GltfImporter");
    meta.SourceHash = MetaFileIO::ComputeHash(vfs, path).Value();
    ASSERT_TRUE(MetaFileIO::Write(vfs, path, meta).Succeeded());
    auto* assets = Managers::AssetManager::Instance();
    ASSERT_TRUE(assets->Registry->Register(meta.AssetUUID, Managers::AssetType::MATERIAL, path, meta).IsOk());
    Importers::AssetMaterial material = {};
    material.MaterialUUID             = meta.AssetUUID;
    material.Name.init(&memory.MainArena, "test");
    ASSERT_TRUE(Managers::AssetManager::IngestMaterial(std::move(material)));
    const auto* slot = assets->UUIDToMaterialSlot.find(meta.AssetUUID);
    ASSERT_NE(slot, nullptr);

    MaterialShadingJob job = {};
    job.SetSubmitter([](void*, void* work, void (*run)(void*)) {
        run(work);
        return true;
    });
    ASSERT_TRUE(job.Request(vfs, path, Rendering::Materials::ShadingModel::Unlit));
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::Pending);
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::Updated);
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::Idle);
    EXPECT_EQ(assets->GPUMeshMaterials[*slot].Shading, Rendering::Materials::ShadingModel::Unlit);
    AssetRecordSnapshot updated = {};
    ASSERT_TRUE(assets->Registry->TryReadRecord(meta.AssetUUID, &updated));
    EXPECT_EQ(updated.Record.State, AssetState::Loaded);
    EXPECT_EQ(updated.Record.Meta.SourceHash, MetaFileIO::ComputeHash(vfs, path).Value());
    const auto loaded_hash = updated.Record.Meta.SourceHash;
    struct SubmitState
    {
        uint32_t Calls = 0;
    } submit;
    job.SetSubmitter(
        [](void* context, void* work, void (*run)(void*)) {
            auto& state = *static_cast<SubmitState*>(context);
            if (++state.Calls == 1)
            {
                run(work);
                return true;
            }
            return false;
        },
        &submit);
    ASSERT_TRUE(job.Request(vfs, path, Rendering::Materials::ShadingModel::Lit));
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::SavedReloadRequired);
    ASSERT_TRUE(assets->Registry->TryReadRecord(meta.AssetUUID, &updated));
    EXPECT_EQ(updated.Record.State, AssetState::Loaded);
    EXPECT_EQ(updated.Record.Meta.SourceHash, loaded_hash);
    EXPECT_NE(updated.Record.Meta.SourceHash, MetaFileIO::ComputeHash(vfs, path).Value());
    EXPECT_EQ(assets->GPUMeshMaterials[*slot].Shading, Rendering::Materials::ShadingModel::Unlit);
    job.SetSubmitter([](void*, void* work, void (*run)(void*)) {
        run(work);
        return true;
    });
    ASSERT_TRUE(job.Request(vfs, path, Rendering::Materials::ShadingModel::Lit));
    job.Close();
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::SavedReloadRequired);
    ASSERT_TRUE(assets->Registry->TryReadRecord(meta.AssetUUID, &updated));
    EXPECT_EQ(updated.Record.State, AssetState::Loaded);
    EXPECT_EQ(updated.Record.Meta.SourceHash, loaded_hash);
    EXPECT_EQ(assets->GPUMeshMaterials[*slot].Shading, Rendering::Materials::ShadingModel::Unlit);
    job.ShutdownAfterWorkersJoined();
    Managers::AssetManager::Shutdown();
    vfs.Shutdown();
}

TEST(MaterialShadingJobTest, CancelledQueuedWorkDoesNotModifyTheMaterial)
{
    Core::Memory::MemoryManager memory = {};
    memory.Initialize(ZMega(SmallArenaMegabytes), {});
    VFSMemoryBackend backend = {};
    backend.Initialize(&memory.MainArena);
    VFSContext vfs = {};
    vfs.Initialize(&memory.MainArena);
    ASSERT_TRUE(vfs.Mount(&backend, VFSPath::Root(), 0).Succeeded());
    const auto        path   = VFSPath::Parse("/material.zematerial").Value();
    constexpr cstring source = R"({"uuid":"00000000-0000-0000-0000-000000000001","name":"test"})";
    ASSERT_TRUE(backend.WriteFile(path, {reinterpret_cast<const uint8_t*>(source), std::strlen(source)}).Succeeded());
    const auto original_hash = MetaFileIO::ComputeHash(vfs, path);
    ASSERT_TRUE(original_hash.Succeeded());
    struct Queue
    {
        void* Work         = nullptr;
        void (*Run)(void*) = nullptr;
    } queue;
    MaterialShadingJob job = {};
    job.SetSubmitter(
        [](void* opaque, void* work, void (*run)(void*)) {
            auto& queued = *static_cast<Queue*>(opaque);
            queued.Work  = work;
            queued.Run   = run;
            return true;
        },
        &queue);
    ASSERT_TRUE(job.Request(vfs, path, Rendering::Materials::ShadingModel::Unlit));
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::Pending);
    job.Close();
    ASSERT_NE(queue.Run, nullptr);
    queue.Run(queue.Work);
    EXPECT_EQ(job.Poll(), MaterialShadingJob::Result::Failed);
    EXPECT_EQ(MetaFileIO::ComputeHash(vfs, path).Value(), original_hash.Value());
    job.ShutdownAfterWorkersJoined();
    vfs.Shutdown();
}
