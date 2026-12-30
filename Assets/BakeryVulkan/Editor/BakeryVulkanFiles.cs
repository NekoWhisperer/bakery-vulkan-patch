using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using UnityEditor;
using UnityEngine;

// Puts BakeryVulkan's files or the original ones into Bakery's folder.
// Only the contents of the DLLs change. Their .meta files stay as they are, and so do their GUIDs.
[InitializeOnLoad]
public static class BakeryVulkanFiles {
    public enum Kind { Missing, Ours, Original, Damaged }

    public struct State {
        public Kind kind;
        public string version;
    }

    public static readonly string[] kNames = {"optix.6.0.0.dll", "optix.1.dll", "OIDN2.dll", "cudart64_91.dll"};
    // The package has them under these names, so that importing it never overwrites a file of Bakery.
    static readonly string[] kPackaged = {"optix.bytes", "optix.bytes", "oidn2.bytes", "oidn2.bytes"};
    static readonly Dictionary<string, State> known = new Dictionary<string, State>();
    static bool waiting;

    static BakeryVulkanFiles() {
        CheckSoon();
    }

    public static string BakeryFolder {
        get { return Path.Combine(Application.dataPath, "Editor/x64/Bakery"); }
    }

    static string PackageFolder {
        get { return Path.Combine(Application.dataPath, "BakeryVulkan/Files"); }
    }

    // Unity ignores folders whose name ends with "~", so these copies are never loaded or built into anything.
    public static string OriginalsFolder {
        get { return Path.Combine(Application.dataPath, "BakeryVulkan/Originals~"); }
    }

    static string ChoiceFile {
        get { return Path.Combine(OriginalsFolder, "choice.txt"); }
    }

    // "vulkan", "nvidia", "keep <version>" (the user does not want to replace that version), or empty
    static string Choice {
        get { return File.Exists(ChoiceFile) ? File.ReadAllText(ChoiceFile).Trim() : ""; }
        set {
            Directory.CreateDirectory(OriginalsFolder);
            File.WriteAllText(ChoiceFile, value);
        }
    }

    // Reads the file itself. Unity's FileVersionInfo does not see the version information of every DLL, and an original
    // file that is not recognised would be lost. So every DLL that is not from BakeryVulkan counts as an original one.
    public static State Look(string path) {
        State s = new State();
        s.version = "";
        FileInfo file = new FileInfo(path);
        if (!file.Exists) {
            s.kind = Kind.Missing;
            return s;
        }
        string key = path + "|" + file.Length + "|" + file.LastWriteTimeUtc.Ticks;
        if (known.ContainsKey(key)) {
            return known[key];
        }
        byte[] b = File.ReadAllBytes(path);
        bool dll = b.Length > 4096 && b[0] == 'M' && b[1] == 'Z';
        if (Find(b, Encoding.ASCII.GetBytes("BakeryVulkan")) < 0 && Find(b, Encoding.Unicode.GetBytes("BakeryVulkan")) < 0) {
            s.kind = dll ? Kind.Original : Kind.Damaged;
        } else {
            s.kind = dll ? Kind.Ours : Kind.Damaged;
            byte[] name = Encoding.Unicode.GetBytes("ProductVersion");
            int at = Find(b, name);
            for (at = at < 0 ? b.Length : at + name.Length; at + 1 < b.Length && b[at] == 0 && b[at + 1] == 0;) {
                at += 2;
            }
            for (; at + 1 < b.Length && (b[at] != 0 || b[at + 1] != 0) && s.version.Length < 20; at += 2) {
                s.version += BitConverter.ToChar(b, at);
            }
            if (s.version == "") {
                s.version = "0.1.0";
            }
        }
        known[key] = s;
        return s;
    }

    static int Find(byte[] b, byte[] text) {
        for (int i = Array.IndexOf(b, text[0]); i >= 0 && i + text.Length <= b.Length; i = Array.IndexOf(b, text[0], i + 1)) {
            int n = 1;
            while (n < text.Length && b[i + n] == text[n]) {
                n++;
            }
            if (n == text.Length) {
                return i;
            }
        }
        return -1;
    }

    public static State[] Installed() {
        State[] s = new State[kNames.Length];
        for (int i = 0; i < s.Length; i++) {
            s[i] = Look(Path.Combine(BakeryFolder, kNames[i]));
        }
        return s;
    }

    public static bool All(State[] states, Kind kind) {
        return Array.TrueForAll(states, delegate(State s) { return s.kind == kind; });
    }

    static bool Any(State[] states, Kind kind) {
        return Array.Exists(states, delegate(State s) { return s.kind == kind; });
    }

    public static List<string> MissingOriginals() {
        List<string> list = new List<string>();
        foreach (string name in kNames) {
            if (Look(Path.Combine(OriginalsFolder, name)).kind != Kind.Original) {
                list.Add(name);
            }
        }
        return list;
    }

    // ---- the check after Unity has started, and after an import
    public static void CheckSoon() {
        if (!waiting && !UnityEditorInternal.InternalEditorUtility.inBatchMode) {
            waiting = true;
            EditorApplication.update += WhenIdle;
        }
    }

    static void WhenIdle() {
        if (EditorApplication.isCompiling || EditorApplication.isUpdating || EditorApplication.isPlayingOrWillChangePlaymode || BakeryVulkanWindow.Baking()) {
            return;
        }
        EditorApplication.update -= WhenIdle;
        waiting = false;
        try {
            Check();
        } catch (Exception e) {
            UnityEngine.Debug.LogError("BakeryVulkan could not check Bakery's files: " + e.Message);
        }
    }

    public static void Check() {
        if (!Directory.Exists(BakeryFolder)) {
            return;
        }
        SaveOriginals();
        State[] now = Installed();
        string choice = Choice;
        if (Any(now, Kind.Original) && choice != "nvidia") {
            string text = choice == "" ? "Bakery uses its original files now. They only work with an Nvidia card.\n\nUse BakeryVulkan instead? It works with AMD, Intel and Nvidia cards that have hardware ray tracing."
                                       : "Bakery's original files are back, probably from an update or an import. They only work with an Nvidia card.\n\nSwitch to BakeryVulkan again?";
            if (EditorUtility.DisplayDialog("BakeryVulkan", text + "\n\nThe original files are saved, and you can switch in Bakery's menu under \"Vulkan settings\".", "Use BakeryVulkan", "Keep the original files")) {
                Report(Use(true));
            } else {
                Choice = "nvidia";
            }
            return;
        }
        if (choice == "nvidia" || !Any(now, Kind.Ours)) {
            return;
        }
        string old = null;
        for (int i = 0; i < now.Length; i++) {
            if (!Same(Path.Combine(PackageFolder, kPackaged[i]), Path.Combine(BakeryFolder, kNames[i]))) {
                old = now[i].kind == Kind.Ours ? now[i].version : old ?? "unknown";
            }
        }
        if (old == null || choice == "keep " + old) {
            return;
        }
        string next = PackageVersion();
        if (EditorUtility.DisplayDialog("BakeryVulkan", "Bakery's folder has files of BakeryVulkan version " + old + ". This package brings version " + next + ".\n\nReplace them?", "Use version " + next, "Keep version " + old)) {
            Report(Use(true));
        } else {
            Choice = "keep " + old;
        }
    }

    static void Report(string error) {
        if (error == null) {
            UnityEngine.Debug.Log("BakeryVulkan: the files in Bakery's folder were replaced.");
        } else {
            EditorUtility.DisplayDialog("BakeryVulkan", error, "OK");
        }
    }

    public static string PackageVersion() {
        return Look(Path.Combine(PackageFolder, kPackaged[0])).version;
    }

    static void SaveOriginals() {
        foreach (string name in kNames) {
            string from = Path.Combine(BakeryFolder, name), to = Path.Combine(OriginalsFolder, name);
            if (Look(from).kind == Kind.Original && !Same(from, to)) {
                Directory.CreateDirectory(OriginalsFolder);
                Copy(from, to);
            }
        }
    }

    // ---- replacing the files
    // Returns null, or what went wrong. All four files change, or none.
    public static string Use(bool vulkan) {
        if (BakeryVulkanWindow.Baking()) {
            return "Bakery is baking. Try again when it is done.";
        }
        List<int> changed = new List<int>();
        string undo = Path.Combine(OriginalsFolder, "undo");
        try {
            SaveOriginals();
            string[] from = new string[kNames.Length];
            for (int i = 0; i < kNames.Length; i++) {
                from[i] = vulkan ? Path.Combine(PackageFolder, kPackaged[i]) : Path.Combine(OriginalsFolder, kNames[i]);
                if (Look(from[i]).kind != (vulkan ? Kind.Ours : Kind.Original)) {
                    return vulkan ? "The file " + from[i] + " is missing or damaged. Import the BakeryVulkan package again."
                                  : "There is no saved copy of the original " + kNames[i] + ". Import that file from Bakery's own package first.";
                }
            }
            Directory.CreateDirectory(undo);
            for (int i = 0; i < kNames.Length; i++) {
                string to = Path.Combine(BakeryFolder, kNames[i]), old = Path.Combine(undo, kNames[i]);
                if (Same(from[i], to)) {
                    continue;
                }
                if (File.Exists(old)) {
                    File.Delete(old);
                }
                if (File.Exists(to)) {
                    Copy(to, old);
                }
                changed.Add(i);
                Copy(from[i], to);
            }
            Choice = vulkan ? "vulkan" : "nvidia";
        } catch (Exception e) {
            string text = "The files could not be replaced: " + e.Message;
            foreach (int i in changed) {
                string to = Path.Combine(BakeryFolder, kNames[i]), old = Path.Combine(undo, kNames[i]);
                try {
                    if (File.Exists(old)) {
                        if (!Same(old, to)) {
                            Copy(old, to);
                        }
                    } else if (File.Exists(to)) {
                        File.Delete(to);
                    }
                } catch (Exception e2) {
                    text += "\n" + kNames[i] + " could not be put back: " + e2.Message + "\nThe previous file is in " + undo;
                }
            }
            return text;
        }
        try {
            Directory.Delete(undo, true);
        } catch (Exception) {
            // only a copy that is not needed any more
        }
        AssetDatabase.Refresh();
        return null;
    }

    // Copies through a second file and compares, so that a full disk or a crash cannot leave half a DLL.
    static void Copy(string from, string to) {
        Directory.CreateDirectory(OriginalsFolder);
        string temp = Path.Combine(OriginalsFolder, "copy.tmp");
        if (File.Exists(temp)) {
            File.Delete(temp);
        }
        File.Copy(from, temp);
        File.SetAttributes(temp, FileAttributes.Normal);
        if (!Same(from, temp)) {
            throw new IOException("the copy of " + from + " is damaged");
        }
        if (File.Exists(to)) {
            File.SetAttributes(to, FileAttributes.Normal);
            File.Delete(to);
        }
        File.Move(temp, to);
    }

    static bool Same(string a, string b) {
        FileInfo x = new FileInfo(a), y = new FileInfo(b);
        if (!x.Exists || !y.Exists || x.Length != y.Length) {
            return false;
        }
        using (FileStream f = x.OpenRead(), g = y.OpenRead()) {
            byte[] p = new byte[1 << 16], q = new byte[1 << 16];
            for (;;) {
                int n = Fill(f, p), m = Fill(g, q);
                if (n != m) {
                    return false;
                }
                for (int i = 0; i < n; i++) {
                    if (p[i] != q[i]) {
                        return false;
                    }
                }
                if (n < p.Length) {
                    return true;
                }
            }
        }
    }

    static int Fill(Stream s, byte[] b) {
        int n = 0, k;
        while (n < b.Length && (k = s.Read(b, n, b.Length - n)) > 0) {
            n += k;
        }
        return n;
    }
}

class BakeryVulkanImport : AssetPostprocessor {
    static void OnPostprocessAllAssets(string[] imported, string[] deleted, string[] moved, string[] movedFrom) {
        foreach (string path in imported) {
            if (path.StartsWith("Assets/BakeryVulkan/Files/") || Array.IndexOf(BakeryVulkanFiles.kNames, Path.GetFileName(path)) >= 0) {
                BakeryVulkanFiles.CheckSoon();
                return;
            }
        }
    }
}
