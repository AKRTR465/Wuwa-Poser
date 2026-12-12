using System.IO;
using System.Text.Json.Nodes;
using WWPoser.Services;

internal static class FrameExportChecks
{
    // The existing 40-actor fixture has 2 s of motion, 3 s of camera and 5 s
    // of expression. Interactive speed, loop and wall-time settings are ignored.
    internal static async Task RunAsync(string tool, string scene, string fixture, Action<bool, string> check)
    {
        async Task<JsonObject[]> Sample(int fps)
        {
            var file = Path.Combine(fixture, $"tracks-{fps}.jsonl");
            string[] args = [scene, fps.ToString(System.Globalization.CultureInfo.InvariantCulture), file];
            (await ProcessRunner.RunAsync(tool, args, fixture)).EnsureSuccess("offline frame check");
            var lines = File.ReadAllLines(file);
            var rows = lines.Select(line => JsonNode.Parse(line)!.AsObject()).ToArray();
            check(rows.Length == 5 * fps + 2 && rows[0]["actors"]!.GetValue<int>() == 40 &&
                  rows[0]["fps"]!.GetValue<int>() == fps && rows[^1]["kind"]!.GetValue<string>() == "complete" &&
                  rows[^1]["frames"]!.GetValue<int>() == 5 * fps, "complete trace including final commit");
            var repeat = await ProcessRunner.RunAsync(tool, args, fixture);
            check(repeat.ExitCode != 0 && File.ReadLines(file).SequenceEqual(lines), "never overwrite an existing trace");
            return rows[1..^1];
        }
        var a = await Sample(30);
        var b = await Sample(60);
        for (int i = 0; i < b.Length; ++i)
        {
            check(b[i]["frame"]!.GetValue<int>() == i && b[i]["seconds"]!.GetValue<double>() == i / 60d &&
                  b[i]["actors"]!.AsArray().Count == 40, "continuous 60 fps samples");
            if (i % 2 != 0) continue;
            var slower = a[i / 2];
            check(slower["frame"]!.GetValue<int>() == i / 2 && JsonNode.DeepEquals(slower["seconds"], b[i]["seconds"]) &&
                  JsonNode.DeepEquals(slower["actors"], b[i]["actors"]) && JsonNode.DeepEquals(slower["camera"], b[i]["camera"]),
                  "all tracks agree at equal times across output rates");
        }
        JsonNode Channel(int i, string channel) => b[i]["actors"]![0]![channel]!;
        check(!JsonNode.DeepEquals(Channel(0, "body"), Channel(120, "body")) &&
               JsonNode.DeepEquals(Channel(120, "body"), Channel(299, "body")), "short body holds final sample");
        check(!JsonNode.DeepEquals(b[0]["camera"], b[180]["camera"]) &&
               JsonNode.DeepEquals(b[180]["camera"], b[299]["camera"]), "moving camera holds final key");
        check(!JsonNode.DeepEquals(Channel(180, "expression"), Channel(299, "expression")), "face continues after camera");
        Console.WriteLine("PASS: frame export 30/60 fps, 40 actors, independent track lengths.");
    }
}
