using System.Threading.Tasks;
using SRD.Utils;
using UnityEngine;

// Windows: Sony's plugin asks the runtime for the number of ELF-MN1s every 200 ms
// (SRDApplicationContext's connection watcher, an async loop). Started from the main thread, each
// of those questions runs on the main thread: on the development PC one took 37-148 ms without the
// ELF-MN1 (4-5 long frames a second), and with
// the ELF-MN1 in a stereo session Unity ran at 53 fps instead of 55-58 with the watcher moved.
// The watcher starts when the plugin's context is first used; here that happens first, from a
// thread-pool thread, so the loop's await has no main-thread context to come back to and every
// question stays off the main thread. Nothing in this app listens to the count it reports.
static class SrdWatchOffMain
{
#if UNITY_STANDALONE_WIN && !UNITY_EDITOR
    // Sony's runtime wrapper (SRDHelper.SRDConstants.XRRuntimeWrapperDLLName), as the plugin declares it.
    [System.Runtime.InteropServices.DllImport("xr_runtime_unity_wrapper", EntryPoint = "srd_xr_GetRealDeviceNum")]
    static extern int GetRealDeviceNum(out uint count);

    [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.BeforeSceneLoad)]
    static void Start()
    {
        // The plugin's settings come from Resources, which only the main thread may load: load them
        // here first, so the watcher's thread finds them already loaded.
        SRDProjectSettings.LoadResourcesOrDefault();
        // Unity loads a native plugin only on the main thread: the runtime's wrapper is loaded here by
        // asking it the same question once (otherwise the watcher's first question, off the main
        // thread, fails and the watcher stops).
        // Without the runtime (not installed) the watcher is left to Sony's code on the main thread,
        // where its errors are only logged.
        try { GetRealDeviceNum(out _); }
        catch (System.Exception e)
        {
            Debug.LogWarning("[Relay] the ELF-MN1 runtime did not answer; its connection watcher stays on the main thread: " + e.Message);
            return;
        }
        try
        {
            Task.Run(() => SRDApplicationContext.ConnectedDeviceCount).Wait();
            Debug.Log("[Relay] the ELF-MN1 connection watcher runs off the main thread");
        }
        catch (System.Exception e)
        {
            Debug.LogWarning("[Relay] could not move the connection watcher: " + e.Message);
        }
    }
#endif
}
