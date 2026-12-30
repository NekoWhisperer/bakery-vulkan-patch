using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Text;
using UnityEditor;
using UnityEngine;

// Settings of BakeryVulkan. The window only writes a small text file, which the DLL reads at the start of each bake step.
public class BakeryVulkanWindow : EditorWindow {
    class Card {
        public string id, name, why;
        public bool usable, inUse;
        public long megabytes, speed;
    }

    static readonly string[] kLibraries = {"BakeryVulkan (AMD, Intel, Nvidia)", "Original files (Nvidia only)"};
    static readonly string[] kLogModes = {"Errors only", "Everything (for debugging)"};
    static readonly string[] kDenoiserModes = {"GPU, or CPU if that fails", "CPU only"};
    const int kTestSeconds = 120;

    readonly List<Card> cards = new List<Card>();
    string gpu = "", gpuName = "", message = "";
    bool debugLog, cpuDenoiser;
    BakeryVulkanFiles.State[] installed = new BakeryVulkanFiles.State[0];
    List<string> missingOriginals = new List<string>();
    Process test;
    DateTime testStart;
    Vector2 scroll;

#if BAKERY_TOOLSMENU
    [MenuItem("Tools/Bakery/Vulkan settings", false, 60)]
#else
    [MenuItem("Bakery/Vulkan settings", false, 60)]
#endif
    static void Open() {
        BakeryVulkanWindow w = GetWindow<BakeryVulkanWindow>();
        w.titleContent = new GUIContent("Bakery Vulkan");
        w.minSize = new Vector2(420, 330);
        w.Show();
    }

    // The same folder that the DLL uses
    static string DataFolder() {
        string d = Environment.GetEnvironmentVariable("BAKERYVK_CACHE");
        if (!string.IsNullOrEmpty(d)) {
            return d;
        }
        d = Environment.GetEnvironmentVariable("LOCALAPPDATA");
        return string.IsNullOrEmpty(d) ? null : Path.Combine(d, "BakeryVulkan");
    }

    static string[] ReadLines(string name) {
        try {
            string folder = DataFolder();
            string path = folder == null ? null : Path.Combine(folder, name);
            return path != null && File.Exists(path) ? File.ReadAllLines(path, Encoding.UTF8) : new string[0];
        } catch (Exception) {
            return new string[0];
        }
    }

    public static bool Baking() {
        // Found by name, so that this file also compiles without Bakery.
        foreach (Assembly a in AppDomain.CurrentDomain.GetAssemblies()) {
            Type t = a.GetType("ftRenderLightmap");
            FieldInfo f = t == null ? null : t.GetField("bakeInProgress", BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static);
            if (f != null && f.FieldType == typeof(bool)) {
                return (bool)f.GetValue(null);
            }
        }
        return false;
    }

    void OnEnable() {
        Reload();
    }

    void OnFocus() {
        Reload();
    }

    void OnDisable() {
        EditorApplication.update -= WaitForTest;
        if (test != null) {
            test.Dispose();
            test = null;
        }
    }

    void OnInspectorUpdate() {
        Repaint();      // shows the start and the end of a bake
    }

    void Reload() {
        gpu = "";
        gpuName = "";
        debugLog = false;
        cpuDenoiser = false;
        foreach (string line in ReadLines("settings.txt")) {
            int eq = line.IndexOf('=');
            if (eq < 0) {
                continue;
            }
            string key = line.Substring(0, eq), value = line.Substring(eq + 1);
            if (key == "gpu") {
                gpu = value == "auto" ? "" : value;
            } else if (key == "gpuName") {
                gpuName = value;
            } else if (key == "log") {
                debugLog = value == "debug";
            } else if (key == "denoiser") {
                cpuDenoiser = value == "cpu";
            }
        }
        cards.Clear();
        foreach (string line in ReadLines("gpus.txt")) {
            string[] v = line.Split('\t');
            if (v.Length < 8 || v[0] != "gpu") {
                continue;
            }
            Card c = new Card();
            c.id = v[1];
            c.usable = v[2] == "1";
            c.inUse = v[3] == "1";
            long.TryParse(v[4], out c.megabytes);
            long.TryParse(v[5], out c.speed);
            c.name = v[6];
            c.why = v[7];
            cards.Add(c);
        }
        installed = BakeryVulkanFiles.Installed();
        missingOriginals = BakeryVulkanFiles.MissingOriginals();
    }

    void Save() {
        try {
            string folder = DataFolder();
            if (folder == null) {
                throw new IOException("Windows gives no folder for application data.");
            }
            Directory.CreateDirectory(folder);
            string path = Path.Combine(folder, "settings.txt"), temp = path + ".new";
            string text = "gpu=" + (gpu == "" ? "auto" : gpu) + "\ngpuName=" + gpuName + "\nlog=" + (debugLog ? "debug" : "errors") + "\ndenoiser=" + (cpuDenoiser ? "cpu" : "auto") + "\n";
            File.WriteAllText(temp, text, new UTF8Encoding(false));
            if (File.Exists(path)) {
                File.Delete(path);
            }
            File.Move(temp, path);
            message = "";
        } catch (Exception e) {
            message = "The settings could not be saved: " + e.Message;
        }
    }

    // Runs the first test of Bakery's own "Detect optimal settings". The DLL lists the cards and measures them meanwhile.
    void StartTest() {
        try {
            string speeds = Path.Combine(DataFolder() ?? "", "speed.txt");
            if (File.Exists(speeds)) {
                File.Delete(speeds);
            }
            ProcessStartInfo info = new ProcessStartInfo();
            info.FileName = Path.Combine(Path.GetFullPath(BakeryVulkanFiles.BakeryFolder), "ftraceRTX.exe");
            info.Arguments = "/sun hwtestdata light 4 0 0 direct0.bin";
            info.WorkingDirectory = Path.GetFullPath(BakeryVulkanFiles.BakeryFolder);
            info.UseShellExecute = false;
            info.CreateNoWindow = true;
            info.EnvironmentVariables["BAKERYVK_TESTCARDS"] = "1";
            test = Process.Start(info);
            testStart = DateTime.UtcNow;
            message = "";
            EditorApplication.update += WaitForTest;
        } catch (Exception e) {
            message = "The test could not be started: " + e.Message;
        }
    }

    void WaitForTest() {
        if (test == null) {
            EditorApplication.update -= WaitForTest;
            return;
        }
        if (!test.HasExited) {
            if ((DateTime.UtcNow - testStart).TotalSeconds < kTestSeconds) {
                return;
            }
            try {
                test.Kill();
            } catch (Exception) {
                // it ended in this moment
            }
            message = "The test took too long and was stopped. Open the log folder and look at log.txt.";
        } else if (test.ExitCode != 0) {
            message = "The test failed. Open the log folder and look at log.txt.";
        }
        EditorApplication.update -= WaitForTest;
        test.Dispose();
        test = null;
        Reload();
        Repaint();
    }

    void OnGUI() {
        scroll = EditorGUILayout.BeginScrollView(scroll);
        bool baking = Baking();
        if (baking) {
            EditorGUILayout.HelpBox("Locked while Bakery is baking.", MessageType.Info);
        }
        EditorGUI.BeginDisabledGroup(baking || test != null);
        bool vulkan = LibraryPopup();
        EditorGUI.EndDisabledGroup();
        EditorGUI.BeginDisabledGroup(baking || test != null || !vulkan);
        EditorGUI.BeginChangeCheck();
        CardPopup();
        cpuDenoiser = EditorGUILayout.Popup("OpenImageDenoise2 runs on", cpuDenoiser ? 1 : 0, kDenoiserModes) == 1;
        debugLog = EditorGUILayout.Popup("Log", debugLog ? 1 : 0, kLogModes) == 1;
        if (EditorGUI.EndChangeCheck()) {
            Save();
        }
        EditorGUILayout.Space();
        EditorGUILayout.LabelField("Graphics cards", EditorStyles.boldLabel);
        if (cards.Count == 0) {
            EditorGUILayout.LabelField("No list yet. Click the button below.");
        }
        foreach (Card c in cards) {
            string text = c.name + ", " + (c.megabytes / 1024f).ToString("0.#") + " GB";
            if (!c.usable) {
                text += ": cannot be used, " + c.why;
            } else if (c.speed > 0) {
                text += ", " + (c.speed / 1e6).ToString("0") + " million rays per second";
            } else if (c.speed < 0) {
                text += ", speed test failed";
            }
            EditorGUILayout.LabelField((c.inUse ? "In use last time: " : "") + text, EditorStyles.wordWrappedLabel);
        }
        if (GUILayout.Button(test != null ? "Testing..." : "Find cards and test their speed")) {
            StartTest();
        }
        EditorGUI.EndDisabledGroup();
        if (GUILayout.Button("Open log folder")) {
            string folder = DataFolder();
            if (folder != null) {
                Directory.CreateDirectory(folder);
                EditorUtility.RevealInFinder(Path.Combine(folder, "log.txt"));
            }
        }
        if (message != "") {
            EditorGUILayout.HelpBox(message, MessageType.Error);
        }
        EditorGUILayout.EndScrollView();
    }

    // Returns whether the settings below it count.
    bool LibraryPopup() {
        bool ours = BakeryVulkanFiles.All(installed, BakeryVulkanFiles.Kind.Ours), originals = BakeryVulkanFiles.All(installed, BakeryVulkanFiles.Kind.Original);
        int now = ours ? 0 : originals ? 1 : -1;
        int next = EditorGUILayout.Popup("Files in use", now, kLibraries);
        if (next != now && next >= 0) {
            message = BakeryVulkanFiles.Use(next == 0) ?? "";
            Reload();
        }
        if (ours) {
            EditorGUILayout.LabelField("Installed version", installed[0].version);
        } else if (!originals) {
            EditorGUILayout.HelpBox("The files in Bakery's folder do not belong together. Choose one of the two sets above.", MessageType.Warning);
        }
        if (missingOriginals.Count > 0) {
            EditorGUILayout.HelpBox("There is no saved copy of these original files: " + string.Join(", ", missingOriginals.ToArray()) + ". You only need them to use an Nvidia card without Vulkan. To save them, import only these files from Bakery's own package. This tool then saves them and offers to switch back.", MessageType.Info);
        }
        return ours;
    }

    void CardPopup() {
        List<string> names = new List<string>(), ids = new List<string>();
        names.Add("Automatic (the fastest one)");
        ids.Add("");
        foreach (Card c in cards) {
            if (c.usable) {
                // a slash would open a submenu, and two equal names would become one entry
                string name = c.name.Replace('/', '-');
                names.Add(names.Contains(name) ? name + " (" + names.Count + ")" : name);
                ids.Add(c.id);
            }
        }
        int now = ids.IndexOf(gpu);
        if (now < 0) {
            names.Add(gpuName.Replace('/', '-') + " (not found)");
            ids.Add(gpu);
            now = ids.Count - 1;
        }
        int next = EditorGUILayout.Popup("Graphics card", now, names.ToArray());
        if (next != now) {
            gpu = ids[next];
            Card c = cards.Find(delegate(Card x) { return x.id == gpu; });
            gpuName = c == null ? "" : c.name;
        }
    }
}
