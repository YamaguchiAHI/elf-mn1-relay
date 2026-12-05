using System.IO;
using UnityEditor;
using UnityEditor.Build;
using UnityEditor.Build.Reporting;
using UnityEditor.SceneManagement;
using UnityEngine;

// Builds MN1 Relay for Windows (x64). From the editor: menu MN1 Relay > Build Windows.
// From a terminal:
//   Unity -batchmode -quit -projectPath UnityApp -buildTarget Win64 -executeMethod RelayBuild.BuildWindows
// This Unity window goes on the ELF-MN1 (Sony's plugin places it); the relay's own window is on the
// PC's screen (Plugins/x86_64/RelayWin.dll, built from Native/RelayWin).
public static class RelayBuild
{
    const string ScenePath = "Assets/Scenes/Main.unity";
    const string ExePath = "Build/Windows/MN1Relay.exe";

    [MenuItem("MN1 Relay/Make scene")]
    public static void MakeScene()
    {
        var scene = EditorSceneManager.NewScene(NewSceneSetup.EmptyScene, NewSceneMode.Single);
        new GameObject("Relay").AddComponent<RelayHost>();
        Directory.CreateDirectory(Path.GetDirectoryName(ScenePath));
        EditorSceneManager.SaveScene(scene, ScenePath);
        EditorBuildSettings.scenes = new[] { new EditorBuildSettingsScene(ScenePath, true) };
    }

    [MenuItem("MN1 Relay/Build Windows")]
    public static void BuildWindows()
    {
        if (!File.Exists(ScenePath)) MakeScene();
        var standalone = NamedBuildTarget.Standalone;
        PlayerSettings.productName = "MN1 Relay";
        PlayerSettings.companyName = "Akemori Soft";
        var icon = AssetDatabase.LoadAssetAtPath<Texture2D>("Assets/Relay/AppIcon.png");
        if (icon != null) PlayerSettings.SetIcons(NamedBuildTarget.Unknown, new[] { icon }, IconKind.Any);
        PlayerSettings.SetApplicationIdentifier(standalone, "com.ahi.mn1relay");
        PlayerSettings.SetScriptingBackend(standalone, ScriptingImplementation.Mono2x);
        // The page's picture reaches Unity as a Direct3D 11 texture.
        PlayerSettings.SetUseDefaultGraphicsAPIs(BuildTarget.StandaloneWindows64, false);
        PlayerSettings.SetGraphicsAPIs(BuildTarget.StandaloneWindows64, new[] { UnityEngine.Rendering.GraphicsDeviceType.Direct3D11 });
        // It keeps drawing while the browser has the focus.
        PlayerSettings.runInBackground = true;
        PlayerSettings.visibleInBackground = true;
        PlayerSettings.forceSingleInstance = true;
        Directory.CreateDirectory(Path.GetDirectoryName(ExePath));
        var report = BuildPipeline.BuildPlayer(new BuildPlayerOptions
        {
            scenes = new[] { ScenePath },
            locationPathName = ExePath,
            target = BuildTarget.StandaloneWindows64,
            targetGroup = BuildTargetGroup.Standalone,
            options = Application.isBatchMode && System.Environment.GetEnvironmentVariable("MN1_DEV_BUILD") == "1" ? BuildOptions.Development : BuildOptions.None,
        });
        Debug.Log($"[RelayBuild] Windows build {report.summary.result}: {report.summary.totalErrors} errors -> {Path.GetFullPath(ExePath)}");
        if (Application.isBatchMode) EditorApplication.Exit(report.summary.result == BuildResult.Succeeded ? 0 : 1);
    }
}
