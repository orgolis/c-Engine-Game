// A script in C# beside those of the guide: an exported game has it built.
using Schizo;

public static class Script {
    public static void OnStart(Api api, uint e) { api.Log("sign: hello from C#"); }
    public static void OnUpdate(Api api, uint e, float dt) { }
}
