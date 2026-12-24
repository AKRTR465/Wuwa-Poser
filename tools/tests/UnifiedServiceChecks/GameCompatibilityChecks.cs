using System.IO;
using System.Text.Json.Nodes;
using WWPoser.Services;
using WwPoser.Compat;

static class GameCompatibilityChecks
{
    public static int Run(string fixture)
    {
        var checks = 0;
        void Check(bool value, string reason) { if (!value) throw new Exception(reason); checks++; }
        void Reject(Action action, string reason)
        {
            try { action(); }
            catch (InvalidDataException) { checks++; return; }
            throw new Exception(reason);
        }

        const string threadFailure = "selected window thread is not registered GameThread";
        var threadResult = new JsonObject { ["reason"] = threadFailure };
        Check(OwnedMmdPlaybackService.StartupFailure(threadResult) == "无法确认当前鸣潮窗口线程是游戏线程",
            "legacy thread-check reports have a readable fallback");
        var threadCheck = new JsonObject();
        threadResult["worker_result"] = new JsonObject { ["game_thread_check"] = threadCheck };
        foreach (var (status, expected) in new[]
        {
            ("read_failed", "无法读取当前兼容配置的游戏线程登记字段"),
            ("registration_flag_mismatch", "当前兼容配置读取到的游戏线程登记标记不符合预期"),
            ("thread_id_mismatch", "当前兼容配置读取到的游戏线程 ID 与窗口线程 ID 不一致")
        })
        {
            threadCheck["status"] = status;
            Check(OwnedMmdPlaybackService.StartupFailure(threadResult) == expected, "thread check explains " + status);
        }
        Check(OwnedMmdPlaybackService.StartupFailure(new JsonObject { ["reason"] = "other failure" }) == "other failure",
            "unrelated startup errors keep the original report");

        var root = Path.Combine(fixture, "compatibility-relocated-functions");
        var contracts = Path.Combine(root, "data", "runtime_contracts");
        var observers = Path.Combine(root, "runtime", "game_integration");
        Directory.CreateDirectory(contracts); Directory.CreateDirectory(observers);
        var labels = new[]
        {
            "ConvertLocalToComponentEvaluate", "SharedSkeletalControlEvaluateCS", "SharedSkeletalControlUpdate", "GroupEvaluate",
            "GroupInitializeBoneReferences", "GroupInitializeModifyBones", "ComponentSpaceTransformGetter",
            "AnimInstanceRootEvaluationCounterWitness", "CachedPoseEvaluationCounterWitness", "SkeletalControlLODAllowed",
            "GroupIsValidToEvaluate", "SharedUpdateInternal"
        };
        var archive = new JsonArray(labels.Select((label, index) => (JsonNode)new JsonObject
        {
            ["label"] = label, ["rva"] = "0xdeadbeef", ["function_bytes_hex"] = index.ToString("x2") + "AABB"
        }).ToArray());
        // A duplicated row may describe the same semantic function from another
        // saved image address. Its bytes must agree; its RVA is unused.
        archive.Add(new JsonObject { ["label"] = "SharedSkeletalControlUpdate", ["rva"] = "0xcafebabe", ["function_bytes_hex"] = "02aabb" });
        var identityFunctions = new JsonArray(
            new JsonObject { ["label"] = "FUObjectArray_AllocateSerialNumber", ["rva"] = "0xdeadbeef", ["function_bytes_hex"] = "1122AABB" },
            new JsonObject { ["label"] = "FWeakObjectPtr_AssignObject", ["rva"] = "0xcafebabe", ["function_bytes_hex"] = "3344CCDD" },
            new JsonObject { ["label"] = "FUObjectArray_AllocateSerialNumber", ["rva"] = "0xfeedface", ["function_bytes_hex"] = "1122aabb" });
        var versionedArchive = Path.Combine(contracts, GameCompat.NativeFunctionEvidenceFile);
        void SaveArchive(string build = GameCompat.SourceBuildSha256) => JsonData.Write(versionedArchive, new JsonObject
        {
            ["source_sha256"] = build, ["functions"] = new JsonArray(archive.Concat(identityFunctions).Select(row => row!.DeepClone()).ToArray())
        });
        SaveArchive();
        var service = new NativeGraphService(root);
        var evidence = service.LoadEvidence();
        var input = evidence.InputWitnesses();
        var expectedInput = new[]
        {
            GameCompat.FunctionLocalToComponentRva, GameCompat.FunctionComponentSpaceTransformGetterRva,
            GameCompat.FunctionAnimInstanceRootEvaluationCounterRva, GameCompat.FunctionCachedPoseEvaluationCounterRva
        };
        Check(input.Select(row => Contract.Number(row!["rva"]!)).SequenceEqual(expectedInput), "relocated input witnesses use generated compatibility addresses, not saved archive RVAs");
        Check(input[0]!["function_bytes_hex"]!.GetValue<string>() == "00aabb", "semantic byte evidence survives address relocation and normalizes hex");
        Check(evidence.RootWitnesses().Select(row => Contract.Number(row!["rva"]!)).SequenceEqual(new[]
        {
            GameCompat.FunctionGroupInitializeBoneReferencesRva, GameCompat.FunctionGroupInitializeModifyBonesRva
        }), "root witnesses also use generated addresses");
        Check(evidence.ActivationWitnesses().Count == 4, "matching duplicated byte evidence is accepted independently of archive addresses");

        File.WriteAllText(Path.Combine(observers, "native_graph_discovery.dll"), "discovery fixture");
        File.WriteAllText(Path.Combine(observers, "observer_installer.exe"), "installer fixture");
        var source = Path.Combine(root, "target.json"); JsonData.Write(source, new JsonObject());
        var staged = Path.Combine(root, "staged"); service.PrepareDiscovery(source, staged, evidence);
        var config = JsonData.ReadObject(Path.Combine(staged, "observe_target.json"));
        Check(Contract.S(config, "compatibility_id") == GameCompat.CompatibilityId,
            "observer staging carries the compiled compatibility ID");
        Check(File.ReadAllText(Path.Combine(staged, "observer_carrier.dll")) == "discovery fixture" &&
            File.ReadAllText(Path.Combine(staged, "observer_installer.exe")) == "installer fixture", "graph observer stages under the installer filenames");

        File.WriteAllText(Path.Combine(observers, "native_identity_bootstrap.dll"), "identity fixture");
        var identityStaged = Path.Combine(root, "identity-staged"); service.PrepareIdentity(source, identityStaged, evidence);
        var identityConfig = JsonData.ReadObject(Path.Combine(identityStaged, "observe_target.json"));
        var stagedFunctions = Contract.A(Contract.O(identityConfig, "native_identity_bootstrap"), "allocator_witnesses");
        Check(stagedFunctions.Select(row => Contract.Number(row!["rva"]!)).SequenceEqual(new[]
        {
            GameCompat.FunctionAllocateSerialNumberRva, GameCompat.FunctionAssignWeakObjectRva
        }), "identity allocator witnesses use generated addresses and collapse matching archived duplicates");
        Check(stagedFunctions[0]!["function_bytes_hex"]!.GetValue<string>() == "1122aabb" && stagedFunctions[1]!["function_bytes_hex"]!.GetValue<string>() == "3344ccdd",
            "identity staging associates saved bytes by semantic function label");
        Check(Contract.S(identityConfig, "compatibility_id") == GameCompat.CompatibilityId &&
            !File.Exists(Path.Combine(identityStaged, "native_identity_registration_contract.json")),
            "identity and allocator evidence are staged in one compatible configuration");
        Check(File.ReadAllText(Path.Combine(identityStaged, "observer_carrier.dll")) == "identity fixture",
            "identity observer uses the same session filename as graph discovery");

        SaveArchive("different-build");
        Reject(() => service.LoadEvidence(), "a witness archive for a different game build is rejected");
        var removedIdentity = identityFunctions[1]!.DeepClone(); identityFunctions.RemoveAt(1); SaveArchive();
        Reject(() => service.PrepareIdentity(source, Path.Combine(root, "identity-missing"), service.LoadEvidence()), "missing identity semantic byte evidence must be rejected");
        identityFunctions.Insert(1, removedIdentity);
        identityFunctions.Add(new JsonObject { ["label"] = "FWeakObjectPtr_AssignObject", ["rva"] = "0x1234", ["function_bytes_hex"] = "ffff" }); SaveArchive();
        Reject(() => service.PrepareIdentity(source, Path.Combine(root, "identity-conflict"), service.LoadEvidence()), "conflicting identity semantic byte evidence must be rejected");
        identityFunctions.RemoveAt(identityFunctions.Count - 1);

        var missing = archive[0]!.DeepClone(); archive.RemoveAt(0); SaveArchive();
        Reject(() => service.LoadEvidence().InputWitnesses(), "missing semantic byte evidence must be rejected even when archive RVAs are populated");
        archive.Insert(0, missing); archive.Add(new JsonObject { ["label"] = labels[0], ["rva"] = "0xdeadbeef", ["function_bytes_hex"] = "ffff" }); SaveArchive();
        Reject(() => service.LoadEvidence().InputWitnesses(), "conflicting byte evidence for one semantic function must be rejected");
        return checks;
    }
}
