using SRD.Core;
using UnityEngine;

// One SRD manager for the whole app: the scene's own, or one made from Resources/Mn1Manager, kept
// across scene loads so the ELF-MN1 is connected only once.
public static class Mn1Host
{
    static SRDManagerBase _manager;

    public static SRDManagerBase Manager
    {
        get
        {
            if (_manager == null) Make();
            return _manager;
        }
    }

    static void Make()
    {
        _manager = Object.FindAnyObjectByType<SRDManagerBase>(FindObjectsInactive.Include);
        if (_manager == null)
        {
            var prefab = Resources.Load<GameObject>("Mn1Manager");
            var go = Object.Instantiate(prefab);
            go.name = prefab.name;
            _manager = go.GetComponent<SRDManagerBase>();
        }
        if (_manager.transform.parent == null) Object.DontDestroyOnLoad(_manager.gameObject);
    }

    /// <summary>The SRD's own placement: upright at the origin, view space scale 1.</summary>
    public static void Upright()
    {
        var m = Manager;
        m.transform.SetPositionAndRotation(Vector3.zero, Quaternion.identity);
        m.transform.localScale = Vector3.one;
        m.SRDViewSpaceScale = 1f;
    }
}
