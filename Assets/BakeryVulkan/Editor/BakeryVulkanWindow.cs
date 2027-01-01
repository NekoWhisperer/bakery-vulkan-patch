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
    const string kDenoiserLabel = "OpenImageDenoise2 runs on";
    static readonly string[] kDenoiserModes = {"GPU, or CPU if that fails", "CPU only"};
    const int kTestSeconds = 120;
    // Title, text, and then a label and a file in Assets/BakeryVulkan for each button
    static readonly string[][] kCredits = {
        new string[] {"BakeryVulkan", "Idea, direction and testing by NekoWhisperer. Code by Claude (Anthropic's AI).\nCopyright 2026 NekoWhisperer. Apache License 2.0.",
            "License", "LICENSE.txt", "Notice", "NOTICE.txt"},
        new string[] {"Open Image Denoise 2.4.1 and 2.5.1", "By Intel. Apache License 2.0. Unchanged files of the official builds.",
            "License", "LICENSE-OpenImageDenoise.txt", "Third-party parts", "LICENSE-OpenImageDenoise-third-party.txt"},
        new string[] {"oneTBB", "By Intel. Apache License 2.0. Comes with Open Image Denoise.",
            "License", "LICENSE-OpenImageDenoise.txt", "Third-party parts", "LICENSE-oneTBB-third-party.txt"},
        new string[] {"glslang 15.1.0", "By the Khronos Group and others. Several licenses.", "Licenses", "LICENSE-glslang.txt"},
        new string[] {"SPIR-V Headers", "By the Khronos Group and others. Comes with glslang.", "License", "LICENSE-SPIRV-Headers.txt"},
        new string[] {"Vulkan-Headers 1.3.296", "By the Khronos Group. Apache License 2.0.", "License", "LICENSE-Vulkan-Headers.txt"},
        new string[] {"GCC 13.2.0 runtime libraries", "By the Free Software Foundation. GPL 3 with the GCC Runtime Library Exception.", "License", "LICENSE-GCC-runtime.txt"},
        new string[] {"MinGW-w64 11.0.1 runtime and winpthreads", "By the MinGW-w64 project. Several licenses.", "Licenses", "LICENSE-MinGW-w64.txt"},
    };

    readonly List<Card> cards = new List<Card>();
    string gpu = "", gpuName = "", message = "", broken = "";
    bool debugLog, cpuDenoiser;
    BakeryVulkanFiles.State[] installed = new BakeryVulkanFiles.State[0];
    List<string> missingOriginals = new List<string>();
    Process test;
    DateTime testStart;
    Vector2 scroll, creditsScroll;
    bool showCredits;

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

    // An open window has read the versions before the check after an import has replaced the files.
    public static void ReloadOpen() {
        foreach (BakeryVulkanWindow w in Resources.FindObjectsOfTypeAll<BakeryVulkanWindow>()) {
            w.Reload();
            w.Repaint();
        }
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
        List<string> files = BakeryVulkanFiles.Broken(false);
        broken = files.Count > 0 ? BakeryVulkanFiles.BrokenText(files) : "";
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

    // Bakery's detection only says "no" if a denoiser fails. This runs the same test on a copy of the image, and says why.
    // see report() in oidn2.cpp
    static string RanOn(string report) {
        switch (report) {
        case "gpu":
            return "Works on GPU";
        case "cpu":
            return "Works on CPU";
        case "fallback":
            return "Works on CPU (fallback)\nThe graphics card could not be used. The reason is in log.txt.";
        }
        return "Works";
    }

    static string TestDenoiser(string exe) {
        // Unity ignores files whose name starts with a dot. A relative path works with every user and folder name.
        const string copy = "hwtestdata/.BakeryVulkan-test.lz4", report = "hwtestdata/.BakeryVulkan-test.txt";
        string folder = Path.GetFullPath(BakeryVulkanFiles.BakeryFolder), image = Path.Combine(folder, copy);
        string source = Path.Combine(folder, "hwtestdata/image.lz4");
        if (!File.Exists(source)) {
            return "Bakery's test image hwtestdata/image.lz4 is missing. Import it from Bakery's package again.";
        }
        string usedOn = Path.Combine(folder, report);
        File.Copy(source, image, true);
        try {
            File.Delete(usedOn);
            ProcessStartInfo info = new ProcessStartInfo();
            info.FileName = Path.Combine(folder, exe);
            info.Arguments = "c " + copy + " " + copy + " 16 0";
            info.WorkingDirectory = folder;
            info.UseShellExecute = false;
            info.CreateNoWindow = true;
            // OIDN2.dll of BakeryVulkan writes there what it really ran on.
            info.EnvironmentVariables["BAKERYVK_DENOISER_REPORT"] = report;
            using (Process p = Process.Start(info)) {
                if (!p.WaitForExit(kTestSeconds * 1000)) {
                    p.Kill();
                    return "took too long and was stopped. Look at log.txt.";
                }
                switch (p.ExitCode) {
                case 0:
                    if (exe == "denoiserOIDN.exe") {
                        return "Works";
                    }
                    return File.Exists(usedOn) ? RanOn(File.ReadAllText(usedOn)) : "Works";
                case unchecked((int)0xC0000135):
                    string missing = "";
                    foreach (string name in new string[] {"nvcuda.dll", "cudart64_91.dll", "OIDN2.dll", "OpenImageDenoise.dll", "tbb.dll"}) {
                        if (!File.Exists(Path.Combine(folder, name))) {
                            missing += " " + name;
                        }
                    }
                    return "cannot start, a DLL is missing:" + (missing == "" ? " not one in Bakery's folder" : missing);
                case unchecked((int)0xC0000139):
                    return "cannot start, a DLL has the wrong version";
                case 244:
                    return "cannot read Bakery's test image. Import hwtestdata/image.lz4 from Bakery's package again.";
                }
                return "failed with error " + p.ExitCode + ". Look at log.txt.";
            }
        } finally {
            File.Delete(image);
            File.Delete(usedOn);
        }
    }

    void TestDenoisers() {
        List<string> files;
        EditorUtility.DisplayProgressBar("BakeryVulkan", "Checking the files", 0.2f);
        try {
            files = BakeryVulkanFiles.Broken(true);
        } finally {
            EditorUtility.ClearProgressBar();
        }
        if (files.Count > 0) {
            EditorUtility.DisplayDialog("BakeryVulkan", BakeryVulkanFiles.BrokenText(files), "OK");
            Reload();
            return;
        }
        string text = "";
        // Bakery's own OIDN2.dll comes without the part for the CPU.
        bool original = BakeryVulkanFiles.Look(Path.Combine(BakeryVulkanFiles.BakeryFolder, "OIDN2.dll")).kind == BakeryVulkanFiles.Kind.Original;
        foreach (string name in new string[] {"OpenImageDenoise", "OpenImageDenoise2"}) {
            string title = name + (name == "OpenImageDenoise" ? " (CPU only): " : original ? " (GPU only): " : " (GPU/CPU): ");
            EditorUtility.DisplayProgressBar("BakeryVulkan", "Testing " + name, 0.5f);
            try {
                text += title + TestDenoiser(name == "OpenImageDenoise" ? "denoiserOIDN.exe" : "denoiserOIDN2.exe") + "\n";
            } catch (Exception e) {
                text += title + "the test could not be started: " + e.Message + "\n";
            } finally {
                EditorUtility.ClearProgressBar();
            }
        }
        if (EditorUtility.DisplayDialog("BakeryVulkan", text + "\nIf Bakery itself still says that they do not work, run its \"Detect optimal settings\" again.", "OK")) {
            UnityEngine.Debug.Log("BakeryVulkan: " + text);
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

    static void OpenLogFolder() {
        string folder = DataFolder();
        if (folder == null) {
            return;
        }
        Directory.CreateDirectory(folder);
        string log = Path.Combine(folder, "log.txt");
        if (File.Exists(log)) {
            EditorUtility.RevealInFinder(log);
        } else {
            // With the log verbosity set to "Errors only" there is no file until something fails.
            EditorUtility.OpenWithDefaultApp(folder);
        }
    }

    static void OpenLicense(string name) {
        string path = Path.Combine(Application.dataPath, "BakeryVulkan/" + name);
        if (File.Exists(path)) {
            EditorUtility.OpenWithDefaultApp(path);
        } else {
            EditorUtility.DisplayDialog("BakeryVulkan", "Assets/BakeryVulkan/" + name + " is missing. Import the package of BakeryVulkan again.", "OK");
        }
    }

    void Credits() {
        creditsScroll = EditorGUILayout.BeginScrollView(creditsScroll);
        for (int i = 0; i < kCredits.Length; i++) {
            string[] c = kCredits[i];
            EditorGUILayout.LabelField(c[0], EditorStyles.boldLabel);
            EditorGUILayout.LabelField(c[1], EditorStyles.wordWrappedLabel);
            EditorGUILayout.BeginHorizontal();
            for (int k = 2; k < c.Length; k += 2) {
                if (GUILayout.Button(c[k], GUILayout.Width(130))) {
                    OpenLicense(c[k + 1]);
                }
            }
            EditorGUILayout.EndHorizontal();
            EditorGUILayout.Space();
            if (i == 0) {
                EditorGUILayout.LabelField("An unofficial project, not made, endorsed or supported by the developer of Bakery, NVIDIA, AMD or Intel. It includes parts of the projects below.", EditorStyles.wordWrappedLabel);
                EditorGUILayout.Space();
            }
        }
        EditorGUILayout.EndScrollView();
        if (GUILayout.Button("Back to the settings")) {
            showCredits = false;
        }
    }

    void OnGUI() {
        if (showCredits) {
            Credits();
            return;
        }
        scroll = EditorGUILayout.BeginScrollView(scroll);
        // The default width cuts off the longest label.
        EditorGUIUtility.labelWidth = EditorStyles.label.CalcSize(new GUIContent(kDenoiserLabel)).x + 10;
        bool baking = Baking();
        string outdated = BakeryVulkanFiles.Outdated();
        if (outdated != null) {
            EditorGUILayout.HelpBox(outdated, MessageType.Warning);
        }
        if (broken != "") {
            EditorGUILayout.HelpBox(broken, MessageType.Error);
        }
        if (baking) {
            EditorGUILayout.HelpBox("Locked while Bakery is baking.", MessageType.Info);
        }
        EditorGUI.BeginDisabledGroup(baking || test != null);
        bool vulkan = LibraryPopup();
        if (GUILayout.Button("Test the denoisers")) {
            TestDenoisers();
            GUIUtility.ExitGUI();
        }
        EditorGUI.EndDisabledGroup();
        if (GUILayout.Button("Open log folder")) {
            OpenLogFolder();
        }
        EditorGUI.BeginDisabledGroup(baking || test != null || !vulkan);
        EditorGUI.BeginChangeCheck();
        CardPopup();
        cpuDenoiser = EditorGUILayout.Popup(kDenoiserLabel, cpuDenoiser ? 1 : 0, kDenoiserModes) == 1;
        debugLog = EditorGUILayout.Popup("Log verbosity", debugLog ? 1 : 0, kLogModes) == 1;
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
        if (message != "") {
            EditorGUILayout.HelpBox(message, MessageType.Error);
        }
        EditorGUILayout.EndScrollView();
        // Outside the scroll view, so it is always at the bottom of the window.
        if (GUILayout.Button("Credits and licenses")) {
            showCredits = true;
        }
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
        } else if (BakeryVulkanFiles.DriverMissing()) {
            EditorGUILayout.HelpBox("nvcuda.dll is missing in Bakery's folder, so the denoisers of Bakery 1.98 and newer cannot start. The button below adds it. If it disappears again, an antivirus program may have removed it.", MessageType.Warning);
        } else if (!originals) {
            EditorGUILayout.HelpBox("The files in Bakery's folder do not belong together. Choose one of the two sets above.", MessageType.Warning);
        }
        if (!originals && GUILayout.Button("Put BakeryVulkan's files in place again")) {
            message = BakeryVulkanFiles.Use(true) ?? "";
            Reload();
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
        int next = EditorGUILayout.Popup("Graphics card selection", now, names.ToArray());
        if (next != now) {
            gpu = ids[next];
            Card c = cards.Find(delegate(Card x) { return x.id == gpu; });
            gpuName = c == null ? "" : c.name;
        }
    }
}
